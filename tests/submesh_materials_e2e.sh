#!/usr/bin/env bash
# 多材质 submesh + 批量网格上传端到端（host.mesh_upload_batch）：
#   scenes/submesh_materials/submesh_materials.scn（+probe.js）在 on_start 里：
#   ① 先跑 3 个非法批次（submesh 未覆盖全部索引 / material 下标越界 / 顶点切片越界）→ 每个返回
#      单个 4B int32 -1，且 "runtime: mesh_upload_batch 校验失败：" 恰好 3 条；随后合法批次句柄
#      从 1 开始（失败不占句柄、不推进计数器）；
#   ② 一次 mesh_upload_batch 上传 3 个 mesh + 5 个 basic 材质（共 6 个 submesh）：
#      mesh A "panels" = 上排横向 3 个四边形面片，同一网格 3 个 submesh 红/绿/蓝；
#      mesh B "badges" = 下排 黄/紫 2 个 submesh（同批第二个 mesh）；
#      mesh C "fallback" = 下排右 1 个 submesh material=-1 → 回退节点 asset.PbrMaterial（青，basic）；
#   ③ 日志断言：成功日志 handles=[1,2,3] meshes=3 materials=5 submeshes=6 verts=24 tris=12 bytes=1296
#      与 JS 解码的 handles/批次明细一致；mesh_path 赋值成功；
#   ④ 像素结构断言（960x540，暗背景、固定相机/灯光）：上排左/中/右纯红/绿/蓝（采样点 (190,151)/
#      (480,151)/(770,151)）；下排黄/紫/青（(168,376)/(379,376)/(770,376)）；面片间隙/右下角仍是背景。
#      **若 gfx 忽略 submesh 范围、整网格被最后一个材质覆盖，红/绿区域会变蓝 → 必须失败**；
#      若节点回退失效，青色区域不是青色 → 失败；
#   ⑤ 拾取：scene_raycast / scene_pick 在三块区域分别命中三个上传网格实体，两排间隙 miss=-1；
#   ⑥ 确定性：两次独立进程同一帧渲染逐字节一致（cmp），且各自合法批次都从 1 开始；
#   ⑦ 生命周期：PROBE_RELOAD=1 第 4 帧 director_load_scene 重载 → 旧 3 个上传网格被释放
#      （"asset caches cleared ... 3 uploaded"）、旧句柄 runtime://1 失效（stale_handle_probe 告警
#      "runtime mesh 'runtime://1' missing"）、新 VM 重跑非法探针后合法批次句柄递增为 [4,5,6]、
#      重载后画面颜色与拾取仍正确；
#   ⑧ 非法批次重跑日志：重载输出 6 条校验失败、2 行 invalid（每次 on_start 3 条 / 1 行）。
set -u
. "$(dirname "$0")/maque_python.sh" 2>/dev/null || true
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"
PLAYER="$1"; SCN="$2"; WORK="$3"

_mq_is_windows() { case "$(uname -s 2>/dev/null || echo unknown)" in MINGW*|MSYS*|CYGWIN*) return 0 ;; *) return 1 ;; esac; }
if ! _mq_is_windows && [ -z "${DISPLAY:-}" ] && [ -z "${WAYLAND_DISPLAY:-}" ]; then
    echo "submesh_materials_e2e: skip（无显示环境）"
    exit 77
fi
[ -f "$SCN" ] || { echo "submesh_materials_e2e: skip（缺 $SCN）"; exit 77; }
DIR="$(dirname "$SCN")"
fail() { echo "submesh_materials_e2e: FAIL $*" >&2; exit 1; }

rm -rf "$WORK"; mkdir -p "$WORK"
unset MAQUE_HEADLESS MAQUE_PRESENT MAQUE_CAPTURE MAQUE_CAPTURE_WGPU MAQUE_CAPTURE_FRAMES \
      MAQUE_MAX_FRAMES MAQUE_IMGUI MAQUE_SHOT MAQUE_SHOT_SEQ MAQUE_ENV_IBL MAQUE_RENDER3D_INFO \
      MAQUE_SHADOW MAQUE_CULL MAQUE_CULL_INFO PROBE_RELOAD PROBE_CULL PROBE_PICK_INFO 2>/dev/null || true
export MAQUE_WINDOW=0x0

no_pipeline_error() {
    if grep -qiE 'validation|WGSL|pipeline.*error|shader.*error' "$1"; then
        cat "$1"; fail "$2 shader/管线错误"
    fi
}

BATCH_OK_1='runtime: mesh_upload_batch handles=[1,2,3] meshes=3 materials=5 submeshes=6 verts=24 tris=12 bytes=1296'
BATCH_OK_2='runtime: mesh_upload_batch handles=[4,5,6] meshes=3 materials=5 submeshes=6 verts=24 tris=12 bytes=1296'
BATCH_DETAIL='[probe] batch meshes=3 materials=5 submeshes=6 verts=24 tris=12 bytes=1296'
PICK_BASE='[probe] pick panels=2 ray=2 badge=3 bray=3 fallback=4 fray=4 screen=2 spick=3 fpick=4 miss=-1 ok=1'
PICK_RELOAD='[probe] pick panels=8 ray=8 badge=9 bray=9 fallback=10 fray=10 screen=8 spick=9 fpick=10 miss=-1 ok=1'

# ① ② ③ ④ ⑤ 基准上传/渲染/拾取/批次明细
timeout 90 "$PLAYER" --shot "$WORK/probe.ppm" --shot-frame 4 --frames 5 "$SCN" >"$WORK/probe.txt" 2>&1 \
    || { cat "$WORK/probe.txt"; fail "probe 场景渲染失败"; }
grep -q "runtime: shot" "$WORK/probe.txt" || { cat "$WORK/probe.txt"; fail "probe 截图未写出"; }
no_pipeline_error "$WORK/probe.txt" probe

# ① 三个非法批次：每个返回单 4B -1；校验失败日志恰好 3 条（失败走校验、不进入 GPU 创建）
grep -qF "[probe] invalid=-1,-1,-1 bytes=4,4,4" "$WORK/probe.txt" \
    || { cat "$WORK/probe.txt"; fail "三个非法批次未全部返回单个 4B -1"; }
[ "$(grep -c 'runtime: mesh_upload_batch 校验失败：' "$WORK/probe.txt")" -eq 3 ] \
    || { cat "$WORK/probe.txt"; fail "非法批次校验失败日志不是 3 条（有非法批次未走校验或失败路径）"; }
if grep -q 'runtime: mesh_upload_batch 失败：' "$WORK/probe.txt"; then
    cat "$WORK/probe.txt"; fail "非法批次出现非校验类失败（应为输入校验拒绝）"
fi

# ② 合法批次：C++ 成功日志（句柄从 1 开始 → 失败不占句柄）与 JS 解码/批次明细一致
[ "$(grep -c 'runtime: mesh_upload_batch handles=' "$WORK/probe.txt")" -eq 1 ] \
    || { cat "$WORK/probe.txt"; fail "合法批次成功日志应恰好 1 条"; }
grep -qF "$BATCH_OK_1" "$WORK/probe.txt" \
    || { cat "$WORK/probe.txt"; fail "合法批次成功日志不符（handles/meshes/materials/submeshes/verts/tris/bytes）"; }
grep -qF "[probe] handles=[1,2,3] ok=1" "$WORK/probe.txt" \
    || { cat "$WORK/probe.txt"; fail "JS 解码句柄不是从 1 开始的 [1,2,3]（失败批次占用了句柄？）"; }
grep -qF "$BATCH_DETAIL" "$WORK/probe.txt" \
    || { cat "$WORK/probe.txt"; fail "JS 侧批次明细与预期不符"; }

# ③ mesh_path 绑定（实体 id：camera=0 sun=1 panels=2 badges=3 fallback=4 stale=5）
grep -qF "[probe] assign panels=2 set=1 badges=3 set=1 fallback=4 set=1" "$WORK/probe.txt" \
    || { cat "$WORK/probe.txt"; fail "三个节点的 runtime:// mesh_path 赋值失败"; }

# ⑤ 拾取：三个上传网格各自命中；空隙 miss=-1
grep -qF "$PICK_BASE" "$WORK/probe.txt" \
    || { cat "$WORK/probe.txt"; fail "scene_raycast/scene_pick 未全部命中上传网格或空隙未 miss"; }

# 基准运行里旧句柄 runtime://1 仍有效（stale_handle_probe 不应告警）；否则无法证明重载后失效
if grep -q "runtime mesh 'runtime://1' missing" "$WORK/probe.txt"; then
    cat "$WORK/probe.txt"; fail "基准运行中 runtime://1 应有效（stale_handle_probe 不应告警 missing）"
fi

# ⑥ 确定性：同一帧两次独立进程渲染逐字节一致；每次合法批次都从 1 开始
timeout 90 "$PLAYER" --shot "$WORK/probe2.ppm" --shot-frame 4 --frames 5 "$SCN" >"$WORK/probe2.txt" 2>&1 \
    || { cat "$WORK/probe2.txt"; fail "probe 二次渲染失败"; }
grep -q "runtime: shot" "$WORK/probe2.txt" || { cat "$WORK/probe2.txt"; fail "probe 二次截图未写出"; }
no_pipeline_error "$WORK/probe2.txt" probe2
grep -qF "$BATCH_OK_1" "$WORK/probe2.txt" \
    || { cat "$WORK/probe2.txt"; fail "二次渲染的合法批次句柄未从 1 开始（跨进程串用句柄？）"; }
cmp -s "$WORK/probe.ppm" "$WORK/probe2.ppm" || fail "两次渲染不一致（非确定性）"

# ⑦ 生命周期：重载清空 + 旧句柄失效 + 重新上传得到递增句柄 + 拾取/画面仍正确
timeout 90 env PROBE_RELOAD=1 "$PLAYER" --shot "$WORK/reload.ppm" --shot-frame 8 --frames 9 "$SCN" \
    >"$WORK/reload.txt" 2>&1 || { cat "$WORK/reload.txt"; fail "重载探针运行失败"; }
grep -q "runtime: shot" "$WORK/reload.txt" || { cat "$WORK/reload.txt"; fail "重载后截图未写出"; }
no_pipeline_error "$WORK/reload.txt" reload
grep -qF "[probe] reload old=1,2,3 path=" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "未触发场景重载"; }
[ "$(grep -c '\[probe\] reload old=' "$WORK/reload.txt")" -eq 1 ] \
    || { cat "$WORK/reload.txt"; fail "场景重载应只触发一次（新 VM 旧句柄 4,5,6 不应再重载）"; }
grep -qE "asset caches cleared on scene switch \([^)]*3 uploaded\)" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载未释放本批 3 个运行时上传网格（缺 3 uploaded）"; }
grep -q "runtime mesh 'runtime://1' missing" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载后旧句柄 runtime://1 未失效（stale_handle_probe 应告警 missing）"; }
[ "$(grep -c 'runtime: mesh_upload_batch handles=' "$WORK/reload.txt")" -eq 2 ] \
    || { cat "$WORK/reload.txt"; fail "重载前后应各有一次合法批次成功日志（共 2 条）"; }
grep -qF "$BATCH_OK_1" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载前合法批次成功日志不符"; }
grep -qF "[probe] handles=[1,2,3] ok=1" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载前 JS 解码句柄不是 [1,2,3]"; }
grep -qF "$BATCH_OK_2" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载后新批次句柄未递增为 [4,5,6]（旧句柄被复用？）"; }
grep -qF "[probe] handles=[4,5,6] ok=1" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载后 JS 解码句柄不是 [4,5,6]"; }
grep -qF "$PICK_RELOAD" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载后上传网格拾取失败（新实体 8/9/10 或 bounds 丢失）"; }

# ⑧ 重载后新 VM 重新执行非法探针（每次 on_start：3 条校验失败 + 1 行 invalid）
[ "$(grep -c 'runtime: mesh_upload_batch 校验失败：' "$WORK/reload.txt")" -eq 6 ] \
    || { cat "$WORK/reload.txt"; fail "重载前后非法批次校验失败日志应共 6 条"; }
[ "$(grep -cF '[probe] invalid=-1,-1,-1 bytes=4,4,4' "$WORK/reload.txt")" -eq 2 ] \
    || { cat "$WORK/reload.txt"; fail "重载前后非法批次 JS 结果应各 1 行（共 2 行）"; }

# ④ ⑦ 像素断言：基准 + 重载后画面
"$PY" - "$WORK" <<'PY' || exit 1
import sys
from pathlib import Path

work = Path(sys.argv[1])


def load(name):
    d = (work / f"{name}.ppm").read_bytes()
    magic, dims, _max, px = d.split(b'\n', 3)
    assert magic == b'P6', magic
    w, h = map(int, dims.split())
    assert len(px) == w * h * 3, (name, w, h, len(px))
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


# 各区域采样中心（图像像素，左上原点）与期望主色（1=该通道接近满值，0=接近 0）。
# 固定相机 (0,0,8) fov_y=42、960x540；面片在 z=0 平面（推导见 probe.js 顶部注释）。
REGIONS = {
    # mesh A "panels"：同一网格的三个 submesh（红/绿/蓝）
    'red(p0)':     (190, 151, (1, 0, 0)),
    'green(p1)':   (480, 151, (0, 1, 0)),
    'blue(p2)':    (770, 151, (0, 0, 1)),
    # mesh B "badges"：同批第二个网格的两个 submesh（黄/紫）
    'yellow(b0)':  (168, 376, (1, 1, 0)),
    'magenta(b1)': (379, 376, (1, 0, 1)),
    # mesh C "fallback"：material=-1 → 节点 asset.PbrMaterial 青色
    'cyan(fb)':    (770, 376, (0, 1, 1)),
}


def check_regions(name, tag):
    w, h, px = load(name)
    assert (w, h) == (960, 540), (tag, w, h)
    bg = rgb(px, w, 10, 10)
    assert sum(bg) < 120, (tag, '背景应偏暗', bg)
    for pt in ((950, 10), (10, 530), (950, 530)):
        c = rgb(px, w, *pt)
        assert sum(abs(c[i] - bg[i]) for i in range(3)) <= 6, (tag, '背景应均匀（暗色清屏）', pt, c, bg)

    for key, (cx, cy, want) in REGIONS.items():
        r, g, b = mean(px, w, cx, cy, 10)
        got = (r, g, b)
        for ch, hi in enumerate(want):
            if hi:
                assert got[ch] > 200, (tag, key, '该通道应接近满值', ch, got)
            else:
                assert got[ch] < 60, (tag, key, '该通道应接近 0', ch, got)
        # 明确给红/绿/蓝打标签：整网格被最后一个材质覆盖时，红/绿/蓝会变成同一种颜色
        if key.startswith('red'):
            assert r > 200 and g < 60 and b < 60, (tag, '红面片应为纯红', got)
        if key.startswith('green'):
            assert g > 200 and r < 60 and b < 60, (tag, '绿面片应为纯绿', got)
        if key.startswith('blue'):
            assert b > 200 and r < 60 and g < 60, (tag, '蓝面片应为纯蓝', got)

    # 面片之间的间隙与画面右下角应仍是背景：证明三个面片是独立四边形、没有整网格覆盖
    for label, (x, y) in (('row-gap', (480, 270)), ('panel-gap', (335, 151)), ('right-bg', (900, 450))):
        c = rgb(px, w, x, y)
        d = sum(abs(c[i] - bg[i]) for i in range(3))
        assert d <= 12, (tag, '应仍是背景', label, (x, y), c, bg)

    # 非背景像素总量：6 块面片约 14.6 万像素，step=4 采样应远多于 5000
    fg = 0
    for y in range(0, h, 4):
        for x in range(0, w, 4):
            c = rgb(px, w, x, y)
            if sum(abs(c[i] - bg[i]) for i in range(3)) > 25:
                fg += 1
    assert fg > 5000, (tag, '非背景像素过少（画面像空的）', fg)
    print(f'submesh_materials_e2e: {tag} pixels PASS (fg={fg})')


check_regions('probe', 'probe')
check_regions('reload', 'reload')
PY

echo "submesh_materials_e2e: PASS"
