#!/usr/bin/env bash
# 3D 物理形状 demo 端到端（scenes/physics3d/shapes.scn，maque.physics3d / Rapier3D）：
#   ① 装配 8 个 3D 体 + features=0x7ff（确认走 Rapier3D 而不是 stub）；
#   ② 脚本自检 PASS：四种形状落定、三层方块塔稳定、射线命中/未命中、接触法线；
#   ③ 两次运行 [game] 日志 + world_trail 一致（确定性）；
#   ④ --shot 第 300 帧：非背景占比 > 0.10，且**画面底部中央**是地面（地平面
#      geometry=2 必须绕 X 转 -90°，否则会立成一堵墙——见 balls.scn/shapes.scn）。
# 只在 -DMAQUE_PHYSICS3D_BACKEND=rapier 的构建注册。
set -u
. "$(dirname "$0")/maque_python.sh" 2>/dev/null || true
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"

PLAYER="$1"
SCENE="$2"
WORK="$3"

[ -f "$SCENE" ] || { echo "physics3d_shapes_e2e: skip（缺场景 $SCENE）"; exit 77; }

rm -rf "$WORK"
mkdir -p "$WORK"
export MAQUE_HEADLESS=1
unset MAQUE_SHOT MAQUE_SHOT_SEQ MAQUE_CAPTURE MAQUE_CAPTURE_WGPU MAQUE_MAX_FRAMES MAQUE_IMGUI \
      MAQUE_PRESENT 2>/dev/null || true
export MAQUE_WINDOW=0x0

fail() { echo "physics3d_shapes_e2e: FAIL $*" >&2; exit 1; }

run_frames() {  # run_frames <log> <frames>
    timeout 240 "$PLAYER" --frames "$2" "$SCENE" >"$1" 2>&1
    local rc=$?
    if [ "$rc" -ne 0 ]; then
        cat "$1"
        fail "player exit=$rc（$2 帧）"
    fi
}

run_frames "$WORK/run1.log" 320
run_frames "$WORK/run2.log" 320

grep -q "8 3D physics body(ies)" "$WORK/run1.log" \
    || { cat "$WORK/run1.log"; fail "3D 物理装配体数不是 8"; }
grep -q "features=0x7ff" "$WORK/run1.log" \
    || { cat "$WORK/run1.log"; fail "features 位不完整（0x7ff）"; }
if grep -q "physics3d_shapes: FAIL" "$WORK/run1.log"; then
    grep "physics3d_shapes: FAIL" "$WORK/run1.log" >&2
    fail "脚本自检失败"
fi
grep -q "physics3d_shapes: PASS" "$WORK/run1.log" \
    || { cat "$WORK/run1.log"; fail "没有 physics3d_shapes: PASS"; }

grep '^\[game\]' "$WORK/run1.log" >"$WORK/game1.txt"
grep '^\[game\]' "$WORK/run2.log" >"$WORK/game2.txt"
diff -u "$WORK/game1.txt" "$WORK/game2.txt" >&2 || fail "两次运行 [game] 日志不一致"
T1=$(grep -o 'world_trail=0x[0-9a-f]*' "$WORK/run1.log" | tail -1)
T2=$(grep -o 'world_trail=0x[0-9a-f]*' "$WORK/run2.log" | tail -1)
[ -n "$T1" ] && [ "$T1" = "$T2" ] || fail "world_trail 不一致（$T1 vs $T2）"

timeout 240 "$PLAYER" --shot "$WORK/demo.ppm" --shot-frame 300 --frames 301 "$SCENE" \
    >"$WORK/shot.log" 2>&1 || { cat "$WORK/shot.log"; fail "截图运行失败"; }
grep -q "runtime: shot" "$WORK/shot.log" || { cat "$WORK/shot.log"; fail "截图未写入"; }
grep -q "physics3d_shapes: PASS" "$WORK/shot.log" || fail "截图帧自检没有 PASS"
[ "${HAVE_PY:-0}" = "1" ] || { echo "physics3d_shapes_e2e: skip（无 Python 3）"; exit 77; }

"$PY" - "$WORK/demo.ppm" <<'PY' || exit 1
import sys
from pathlib import Path

d = Path(sys.argv[1]).read_bytes()
magic, dims, _max, px = d.split(b'\n', 3)
assert magic == b'P6', magic
w, h = map(int, dims.split())


def at(x, y):
    i = (y * w + x) * 3
    return px[i], px[i + 1], px[i + 2]


base = at(2, 2)


def far(c):
    return abs(c[0] - base[0]) + abs(c[1] - base[1]) + abs(c[2] - base[2]) > 30


diff = 0
for i in range(0, len(px), 3):
    if abs(px[i] - base[0]) + abs(px[i + 1] - base[1]) + abs(px[i + 2] - base[2]) > 30:
        diff += 1
ratio = diff / (w * h)
bottom = far(at(w // 2, h - 40))
top = not far(at(w - 40, 40))
print(f'physics3d_shapes_e2e: {w}x{h} nonbg={ratio:.3f} bottom_floor={bottom} top_clear={top}')
sys.exit(0 if (ratio > 0.10 and bottom and top) else 1)
PY

echo "physics3d_shapes_e2e: PASS（四形状 + 方块塔落定、射线、接触；确定性 + 地面朝向截图）"
