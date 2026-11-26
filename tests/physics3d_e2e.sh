#!/usr/bin/env bash
# 3D 物理端到端（maque.physics3d / Rapier3D）：
#   ① 组件装配建体（body_count = 6）② 重力落地稳定（球/盒 y≈0.5，静态体不动）
#   ③ 冲量立即改速度 ④ 射线命中/反向未命中 + 命中点/单位法线
#   ⑤ 接触对 + 单位法线
# 需要 -DMAQUE_PHYSICS3D_BACKEND=rapier 的构建；stub 构建会打印"未启用 Rapier3D"→ SKIP(77)。
set -u
. "$(dirname "$0")/maque_python.sh"
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"

PLAYER="$1"
SCENE="$2"
WORK="$3"

rm -rf "$WORK"
mkdir -p "$WORK"
export MAQUE_HEADLESS=1
unset MAQUE_SHOT MAQUE_SHOT_SEQ MAQUE_CAPTURE MAQUE_CAPTURE_WGPU MAQUE_IMGUI 2>/dev/null || true

fail() { echo "physics3d_e2e: FAIL $*" >&2; exit 1; }

timeout 180 "$PLAYER" --frames 260 "$SCENE" > "$WORK/run.log" 2>&1
RC=$?
if [ "$RC" -ne 0 ]; then
    cat "$WORK/run.log"
    # stub 构建：3D 物理未编译 → 跳过（不是回归）。
    if grep -q "未启用 Rapier3D" "$WORK/run.log"; then
        echo "physics3d_e2e: SKIP（构建未启用 MAQUE_PHYSICS3D_BACKEND=rapier）"
        exit 77
    fi
    fail "player exit=$RC"
fi

if grep -q "physics3d: FAIL" "$WORK/run.log"; then
    grep "physics3d: FAIL" "$WORK/run.log" >&2
    fail "脚本自检失败"
fi
grep -q "physics3d: PASS" "$WORK/run.log" || { cat "$WORK/run.log"; fail "没有 physics3d: PASS"; }

# 装配日志：body 数 + features 位（确认真的走了 Rapier3D 后端而不是静默空跑）。
grep -q "3D physics body(ies)" "$WORK/run.log" || { cat "$WORK/run.log"; fail "缺少 3D physics 装配日志"; }
grep -q "features=0x7ff" "$WORK/run.log" || { cat "$WORK/run.log"; fail "features 位不完整"; }

echo "physics3d_e2e: PASS（组件建体、落地稳定、冲量、射线、接触；headless 260 帧）"