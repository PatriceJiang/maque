#!/usr/bin/env bash
# MQM v1 runtime-model end-to-end (Sculta-inspired .mqm DSL + model.* API):
#   scenes/runtime_model/runtime_model.scn (models/turret.mqm, models/crate.mqm, model_probe.js)
#   ① model.load/compile errors: missing file + malformed DSL return -1 + last_error;
#   ② two multi-material models load/instantiate; node hierarchy, pivot local positions, materials,
#      instance lookups, inline compile, release lifetime, invalid handle diagnostics;
#   ③ picking maps a leaf hit back to the model instance root;
#   ④ screenshot structure: orange accent/lens on the turret, textured crate, lit ground/sky;
#   ⑤ deterministic repeated render;
#   ⑥ PROBE_RELOAD=1: caches clear (15 uploaded meshes, 2 models, 1 texture), handles move on
#      (1/2 -> 4/5), old handle invalid, params applied (crate body_w 1.3 / accent blue).
set -u
. "$(dirname "$0")/maque_python.sh" 2>/dev/null || true
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"
PLAYER="$1"; SCN="$2"; WORK="$3"

_mq_is_windows() { case "$(uname -s 2>/dev/null || echo unknown)" in MINGW*|MSYS*|CYGWIN*) return 0 ;; *) return 1 ;; esac; }
if ! _mq_is_windows && [ -z "${DISPLAY:-}" ] && [ -z "${WAYLAND_DISPLAY:-}" ]; then
    echo "runtime_model_e2e: skip（无显示环境）"
    exit 77
fi
[ -f "$SCN" ] || { echo "runtime_model_e2e: skip（缺 $SCN）"; exit 77; }
fail() { echo "runtime_model_e2e: FAIL $*" >&2; exit 1; }

rm -rf "$WORK"; mkdir -p "$WORK"
unset MAQUE_HEADLESS MAQUE_PRESENT MAQUE_CAPTURE MAQUE_CAPTURE_WGPU MAQUE_CAPTURE_FRAMES \
      MAQUE_MAX_FRAMES MAQUE_IMGUI MAQUE_SHOT MAQUE_SHOT_SEQ MAQUE_ENV_IBL MAQUE_RENDER3D_INFO \
      MAQUE_SHADOW PROBE_RELOAD 2>/dev/null || true
export MAQUE_WINDOW=0x0

no_pipeline_error() {
    if grep -qiE 'validation|WGSL|pipeline.*error|shader.*error' "$1"; then
        cat "$1"; fail "$2 shader/管线错误"
    fi
}

# ---- ①②③⑤ base run ----
timeout 90 "$PLAYER" --shot "$WORK/model.ppm" --shot-frame 4 --frames 5 "$SCN" >"$WORK/model.txt" 2>&1 \
    || { cat "$WORK/model.txt"; fail "model 场景渲染失败"; }
grep -q "runtime: shot" "$WORK/model.txt" || { cat "$WORK/model.txt"; fail "截图未写出"; }
no_pipeline_error "$WORK/model.txt" model

grep -q "missing=-1 err=1" "$WORK/model.txt" || { cat "$WORK/model.txt"; fail "缺失 .mqm 未报错"; }
grep -q "bad_compile=-1 err=1 formatted=1" "$WORK/model.txt" || { cat "$WORK/model.txt"; fail "非法 DSL 未返回格式化错误"; }
grep -q "model loaded handle=1 'turret' from '/models/turret.mqm' parts=9 groups=3 materials=5" "$WORK/model.txt" \
    || { cat "$WORK/model.txt"; fail "turret 编译统计不符"; }
grep -q "model loaded handle=2 'crate' from '/models/crate.mqm' parts=6 groups=2 materials=4" "$WORK/model.txt" \
    || { cat "$WORK/model.txt"; fail "crate 编译统计不符"; }
grep -q "palette armor,gunmetal,brass,lens,accent yaw_armor_idx=3 missing_idx=-1" "$WORK/model.txt" \
    || { cat "$WORK/model.txt"; fail "调色板/part_index 不符"; }
grep -q "model instantiate handle=1 root=3 groups=3 parts=9" "$WORK/model.txt" \
    || { cat "$WORK/model.txt"; fail "turret 实例化失败"; }
grep -q "model instantiate handle=2 root=16 groups=2 parts=6" "$WORK/model.txt" \
    || { cat "$WORK/model.txt"; fail "crate 实例化失败"; }
grep -q "nodes yaw=5 barrel=6 lid=18 path_ok=1 root=3,16" "$WORK/model.txt" \
    || { cat "$WORK/model.txt"; fail "分组节点/路径查找不符"; }
grep -q "local yaw=0,0.6,0 barrel=0,0.46,0.28 lid=0,0.68,-0.43" "$WORK/model.txt" \
    || { cat "$WORK/model.txt"; fail "分组枢轴局部位置不符"; }
grep -q "material part=10 armor rough=0.38 metallic=0.85 base_r=0.1" "$WORK/model.txt" \
    || { cat "$WORK/model.txt"; fail "armor 材质字段不符"; }
grep -q "accent base_r=1 base_g=0.19 metallic=0.15" "$WORK/model.txt" \
    || { cat "$WORK/model.txt"; fail "accent 材质（sRGB→线性）不符"; }
grep -q "accent name=accent" "$WORK/model.txt" || { cat "$WORK/model.txt"; fail "材质名不符"; }
grep -q "tweak roughness=0.22" "$WORK/model.txt" || { cat "$WORK/model.txt"; fail "运行时材质改写失败"; }
grep -q "instance_count part=9 crate=6 root_of_part=3 model_of_root=1 accent_leaf=15 accent_idx=8 bad_leaf=-1" "$WORK/model.txt" \
    || { cat "$WORK/model.txt"; fail "实例查询/归属映射不符"; }
grep -q "compile h=3 parts=1 root=25 valid=1" "$WORK/model.txt" || { cat "$WORK/model.txt"; fail "内联 compile 实例化失败"; }
grep -q "release_live=0 err=1" "$WORK/model.txt" || { cat "$WORK/model.txt"; fail "有存活实例时 release 应失败"; }
grep -q "release_after_destroy=1 valid=0" "$WORK/model.txt" || { cat "$WORK/model.txt"; fail "销毁实例后 release 应成功"; }
grep -q "invalid root=-1 parts=0 err=1" "$WORK/model.txt" || { cat "$WORK/model.txt"; fail "非法句柄诊断不符"; }
grep -q "pick hit=11 owner=3 root=3 ok=1" "$WORK/model.txt" || { cat "$WORK/model.txt"; fail "运行时模型拾取/归属失败"; }
grep -qE "second root=[0-9]+ parts=9 model=1 leaf=[0-9]+ ok=1" "$WORK/model.txt" \
    || { cat "$WORK/model.txt"; fail "同句柄第二实例（共享网格/归属）不符"; }
grep -q "release_turret_live=0" "$WORK/model.txt" || { cat "$WORK/model.txt"; fail "多实例存活时 release 应失败"; }
n_upload=$(grep -c "runtime: mesh_upload handle=" "$WORK/model.txt" || true)
[ "$n_upload" -eq 16 ] || { cat "$WORK/model.txt"; fail "mesh_upload 次数=$n_upload（同句柄第二实例不应重复上传；期望 16 = 9 turret + 6 crate + 1 mini）"; }

# ---- ⑤ determinism ----
timeout 90 "$PLAYER" --shot "$WORK/model2.ppm" --shot-frame 4 --frames 5 "$SCN" >"$WORK/model2.txt" 2>&1 \
    || { cat "$WORK/model2.txt"; fail "二次渲染失败"; }
cmp -s "$WORK/model.ppm" "$WORK/model2.ppm" || fail "两次渲染不一致（非确定性）"

# ---- ⑥ reload: caches + handles + params ----
timeout 90 env PROBE_RELOAD=1 "$PLAYER" --shot "$WORK/reload.ppm" --shot-frame 8 --frames 9 "$SCN" >"$WORK/reload.txt" 2>&1 \
    || { cat "$WORK/reload.txt"; fail "重载探针运行失败"; }
grep -q "runtime: shot" "$WORK/reload.txt" || { cat "$WORK/reload.txt"; fail "重载后截图未写出"; }
no_pipeline_error "$WORK/reload.txt" reload
grep -q "reload_trigger old=1 frame=4" "$WORK/reload.txt" || { cat "$WORK/reload.txt"; fail "未触发场景重载"; }
grep -q "asset caches cleared on scene switch (1 textures, 0 meshes, 0 env, 0 env_cube, 0 clips, 0 skeletons, 0 morph, 0 gltf, 15 uploaded, 2 models)" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载未释放运行时模型/网格/贴图"; }
grep -q "model loaded handle=4 'turret' from '/models/turret.mqm' parts=9 groups=3 materials=5" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载后 turret 句柄/统计不符"; }
grep -q "model loaded handle=5 'crate' from '/models/crate.mqm' parts=6 groups=2 materials=4" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载后 crate 句柄/统计不符"; }
grep -qE "model instantiate handle=5 root=[0-9]+ groups=2 parts=6.*bounds=\(-0\.670,0\.000,-0\.430\)\.\.\(0\.670,0\.790,0\.455\)" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载后参数覆盖（crate body_w=1.3）未生效"; }
grep -q "reload old_valid=0 old=1 new=4 crate_new=5" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "旧句柄未失效或新句柄未递增"; }
grep -q "accent base_r=0.02 base_g=0.6 metallic=0.15" "$WORK/reload.txt" \
    || { cat "$WORK/reload.txt"; fail "重载后 accent 参数覆盖未生效"; }

# ---- ④ pixel assertions ----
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


def stats(name):
    w, h, px = load(name)
    bg = rgb(px, w, 10, 10)
    fg = warm = green = cyan = 0
    for y in range(h):
        for x in range(w):
            r, g, b = rgb(px, w, x, y)
            if abs(r - bg[0]) + abs(g - bg[1]) + abs(b - bg[2]) > 25:
                fg += 1
            if r > 130 and r > g * 1.5 and g > b * 1.3:
                warm += 1
            if g > r * 1.08 and g > b * 1.15 and g > 40:
                green += 1
            if b > 140 and g > 120 and r < 100:
                cyan += 1
    return w, h, bg, fg, warm, green, cyan


# ---- base: 960x540, dark sky, lit ground, orange muzzle/lens, green textured crate ----
w, h, bg, fg, warm, green, cyan = stats('model')
assert (w, h) == (960, 540), (w, h)
assert sum(bg) < 120, ('天空应偏暗', bg)
assert sum(rgb(load('model')[2], w, 480, 500)) > 300, '地面应被照亮'
assert fg > 150000, ('非背景像素过少', fg)
assert warm > 1500, ('炮口/镜片橙色区域过少', warm)
assert green > 8000, ('板条箱绿色区域过少', green)

# ---- reload: params -> blue accent + teal crate, still rendered ----
wr, hr, bgr, fgr, warmr, greenr, cyanr = stats('reload')
assert (wr, hr) == (960, 540), (wr, hr)
assert sum(bgr) < 120, ('重载后天空应偏暗', bgr)
assert fgr > 100000, ('重载后非背景像素过少', fgr)
assert cyanr > 1000, ('重载后蓝色 accent 参数未出现在画面', cyanr)

print(f'runtime_model_e2e: pixels PASS base(fg={fg},warm={warm},green={green}) reload(fg={fgr},cyan={cyanr})')
PY

echo "runtime_model_e2e: PASS"
