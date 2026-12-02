#!/usr/bin/env bash
# 2D 物理 demo 端到端（scenes/physics2d/stack.scn；native 与 Rapier 2D 后端同源）：
#   ① 组件装配 9 个 2D 体（地面 + 4 层方块 + 3 球 + Kinematic 平台）；
#   ② 脚本自检 PASS：堆叠/弹球落定、接触对、射线命中/未命中、Kinematic 平台位置；
#   ③ 两次运行 [game] 日志 + world_trail 逐字节一致（确定性）；
#   ④ --shot 第 210 帧：非背景像素占比 > 0.05（demo 真的渲染出来了）。
set -u
. "$(dirname "$0")/maque_python.sh" 2>/dev/null || true
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"

PLAYER="$1"
SCENE="$2"
WORK="$3"

[ -f "$SCENE" ] || { echo "physics2d_e2e: skip（缺场景 $SCENE）"; exit 77; }

rm -rf "$WORK"
mkdir -p "$WORK"
export MAQUE_HEADLESS=1
unset MAQUE_SHOT MAQUE_SHOT_SEQ MAQUE_CAPTURE MAQUE_CAPTURE_WGPU MAQUE_MAX_FRAMES MAQUE_IMGUI \
      MAQUE_PRESENT 2>/dev/null || true
export MAQUE_WINDOW=0x0

fail() { echo "physics2d_e2e: FAIL $*" >&2; exit 1; }

run_frames() {  # run_frames <log> <frames>
    timeout 180 "$PLAYER" --frames "$2" "$SCENE" >"$1" 2>&1
    local rc=$?
    if [ "$rc" -ne 0 ]; then
        cat "$1"
        fail "player exit=$rc（$2 帧）"
    fi
}

run_frames "$WORK/run1.log" 240
run_frames "$WORK/run2.log" 240

grep -q "9 physics body(ies) from components" "$WORK/run1.log" \
    || { cat "$WORK/run1.log"; fail "2D 物理装配体数不是 9"; }
if grep -q "physics2d: FAIL" "$WORK/run1.log"; then
    grep "physics2d: FAIL" "$WORK/run1.log" >&2
    fail "脚本自检失败"
fi
grep -q "physics2d: PASS" "$WORK/run1.log" \
    || { cat "$WORK/run1.log"; fail "没有 physics2d: PASS"; }

# ③ 确定性：脚本可见状态（[game] 行）与终局 world_trail 两跑一致。
grep '^\[game\]' "$WORK/run1.log" >"$WORK/game1.txt"
grep '^\[game\]' "$WORK/run2.log" >"$WORK/game2.txt"
diff -u "$WORK/game1.txt" "$WORK/game2.txt" >&2 || fail "两次运行 [game] 日志不一致"
T1=$(grep -o 'world_trail=0x[0-9a-f]*' "$WORK/run1.log" | tail -1)
T2=$(grep -o 'world_trail=0x[0-9a-f]*' "$WORK/run2.log" | tail -1)
[ -n "$T1" ] && [ "$T1" = "$T2" ] || fail "world_trail 不一致（$T1 vs $T2）"

# ④ 渲染：第 210 帧截图（自检同帧）；非背景占比 > 0.05。
timeout 180 "$PLAYER" --shot "$WORK/demo.ppm" --shot-frame 210 --frames 211 "$SCENE" \
    >"$WORK/shot.log" 2>&1 || { cat "$WORK/shot.log"; fail "截图运行失败"; }
grep -q "runtime: shot" "$WORK/shot.log" || { cat "$WORK/shot.log"; fail "截图未写入"; }
grep -q "physics2d: PASS" "$WORK/shot.log" || fail "截图帧自检没有 PASS"
[ "${HAVE_PY:-0}" = "1" ] || { echo "physics2d_e2e: skip（无 Python 3，无法校验 PPM）"; exit 77; }

"$PY" - "$WORK/demo.ppm" <<'PY' || exit 1
import sys
from pathlib import Path

d = Path(sys.argv[1]).read_bytes()
magic, dims, _max, px = d.split(b'\n', 3)
assert magic == b'P6', magic
w, h = map(int, dims.split())
base = px[0:3]
diff = 0
for i in range(0, len(px), 3):
    if abs(px[i] - base[0]) + abs(px[i + 1] - base[1]) + abs(px[i + 2] - base[2]) > 30:
        diff += 1
ratio = diff / (w * h)
print(f'physics2d_e2e: {w}x{h} nonbg={ratio:.3f}')
sys.exit(0 if ratio > 0.05 else 1)
PY

echo "physics2d_e2e: PASS（9 体、堆叠/弹跳落定、接触、射线、Kinematic 平台；确定性 + 截图）"
