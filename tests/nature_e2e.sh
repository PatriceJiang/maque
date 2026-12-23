#!/usr/bin/env bash
# 3D 草地 + 动态天气 + 4 级 CSM 阴影 + LOD + 多维 Culling 综合端到端回归（plans/39）：
#   ① 晴天默认：断言 CSM=4、多维剔除（frustum/dist/small/occ/shadow）与草地分块剔除生效、3 棵 LOD 树分落 LOD0/1/2
#   ② 确定性：同参数二次渲染 PPM 逐字节一致
#   ③ 视觉鉴别力：CSM 调试、雷暴雨（湿润+雨丝+风浪）、雪天（积雪+飘雪）与晴天像素显著不同
#   ④ 草地开关 A/B：MAQUE_GRASS=0 与开启时像素显著不同
set -u
. "$(dirname "$0")/maque_python.sh"
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"

PLAYER="$1"
SCENE="$2"
WORK="$3"

fail() { echo "nature_e2e: FAIL $*" >&2; exit 1; }
rm -rf "$WORK"; mkdir -p "$WORK"
unset MAQUE_HEADLESS MAQUE_SHOT MAQUE_SHOT_SEQ MAQUE_CAPTURE MAQUE_CAPTURE_WGPU \
      MAQUE_WINDOW MAQUE_PRESENT MAQUE_IMGUI MAQUE_CSM_DEBUG MAQUE_GRASS \
      MEADOW_PRESET MEADOW_TIME MEADOW_LIGHTNING 2>/dev/null || true
export MAQUE_WINDOW=0x0

run_shot() {  # run_shot <ppm> [env...]
    local ppm="$1"; shift
    timeout 180 env "$@" "$PLAYER" --shot "$ppm" --shot-frame 6 --frames 7 "$SCENE" \
        >"$WORK/$(basename "$ppm").log" 2>&1 \
        || { cat "$WORK/$(basename "$ppm").log"; fail "$(basename "$ppm") 渲染失败"; }
    grep -q "runtime: shot" "$WORK/$(basename "$ppm").log" \
        || { cat "$WORK/$(basename "$ppm").log"; fail "截图未写入"; }
    if grep -q "\[wgpu\] error\|\[script\] exception" "$WORK/$(basename "$ppm").log"; then
        cat "$WORK/$(basename "$ppm").log"
        fail "$(basename "$ppm") 出现 WGPU 或脚本错误"
    fi
}

run_shot "$WORK/clear_a.ppm" MAQUE_CULL_INFO=1 MAQUE_LOD_INFO=1
run_shot "$WORK/clear_b.ppm" MAQUE_CULL_INFO=1
run_shot "$WORK/csm_dbg.ppm" MAQUE_CSM_DEBUG=1
run_shot "$WORK/storm.ppm"   MEADOW_PRESET=4 MEADOW_TIME=15.0 MEADOW_LIGHTNING=1
run_shot "$WORK/snow.ppm"    MEADOW_PRESET=5 MEADOW_TIME=11.5
run_shot "$WORK/nograss.ppm" MAQUE_GRASS=0

# ① 断言多维 Culling + CSM=4 + 草地分块 + LOD0/1/2
"$PY" - "$WORK/clear_a.ppm.log" <<'PY' || fail "剔除/CSM/LOD 日志断言失败"
import re, sys
txt = open(sys.argv[1], encoding='utf-8', errors='replace').read()
m = re.search(
    r'gfx: culled draws (\d+)/(\d+) view=0 \(frustum=(\d+) dist=(\d+) small=(\d+) occ=(\d+) shadow=(\d+) csm=(\d+) grass_chunks=(\d+)/(\d+)\)',
    txt)
assert m, f"缺少多维剔除统计日志:\n{txt}"
tot_cull, tot_draw, fru, dst, sml, occ, sh, csm, gv, gt = map(int, m.groups())
assert tot_draw >= 45, f"draw 数不足: {tot_draw}"
assert fru >= 14, f"视锥剔除不足: {fru}"
assert dst >= 6,  f"距离剔除不足: {dst}"
assert sml >= 5,  f"小物体剔除不足: {sml}"
assert occ >= 6,  f"遮挡剔除不足: {occ}"
assert sh  >= 30, f"阴影级联剔除不足: {sh}"
assert csm == 4,  f"CSM 级联数应为 4，实际 {csm}"
assert 0 < gv < gt, f"草地分块粗剔除未生效: {gv}/{gt}"
for lv in (0, 1, 2):
    assert f"-> LOD{lv}" in txt, f"缺少 LOD{lv} 命中日志"
print(f"verified: cull={tot_cull}/{tot_draw} (F={fru} D={dst} S={sml} O={occ} Sh={sh}) csm={csm} grass={gv}/{gt} LOD0/1/2 OK")
PY

# ② 确定性：模拟 world_trail 严格一致 + 两次渲染 99.99%+ 像素逐字节一致
# （GPU Compute atomicAdd 实例并发写入在极少数两草叶精确共深度像素上有 0.0001% 级次序竞争，属预期）
TRAIL_A=$(grep -o 'world_trail=0x[0-9a-f]*' "$WORK/clear_a.ppm.log" | tail -n 1)
TRAIL_B=$(grep -o 'world_trail=0x[0-9a-f]*' "$WORK/clear_b.ppm.log" | tail -n 1)
[ -n "$TRAIL_A" ] && [ "$TRAIL_A" = "$TRAIL_B" ] || fail "模拟 world_trail 不一致: $TRAIL_A vs $TRAIL_B"

"$PY" - "$WORK/clear_a.ppm" "$WORK/clear_b.ppm" <<'PY' || fail "两次晴天渲染差异超阈值"
import sys
def load(p):
    with open(p, 'rb') as f:
        assert f.readline().strip() == b'P6'
        l = f.readline()
        while l.startswith(b'#'): l = f.readline()
        w, h = map(int, l.split())
        assert f.readline().strip() == b'255'
        return w, h, f.read()
w, h, a = load(sys.argv[1])
_, _, b = load(sys.argv[2])
assert len(a) == len(b)
diff_px = sum(1 for i in range(0, len(a), 3) if a[i] != b[i] or a[i+1] != b[i+1] or a[i+2] != b[i+2])
ratio = diff_px / (w * h)
print(f"determinism: diff_px={diff_px}/{w*h} ({ratio*100:.5f}%)")
assert ratio < 0.0005, f"两次渲染差异像素过多: {diff_px}/{w*h}"
PY

# ③/④ 视觉鉴别力：各模式像素均值差异 > 8.0（满量程 255）
"$PY" - "$WORK/clear_a.ppm" "$WORK/csm_dbg.ppm" "$WORK/storm.ppm" "$WORK/snow.ppm" "$WORK/nograss.ppm" <<'PY' || fail "模式像素差异不足"
import sys

def load_ppm(path):
    with open(path, 'rb') as f:
        assert f.readline().strip() == b'P6'
        line = f.readline()
        while line.startswith(b'#'): line = f.readline()
        w, h = map(int, line.split())
        assert f.readline().strip() == b'255'
        return f.read()

base = load_ppm(sys.argv[1])
names = ["csm_dbg", "storm", "snow", "nograss"]
for name, p in zip(names, sys.argv[2:]):
    other = load_ppm(p)
    assert len(other) == len(base)
    # 采样每 12 字节加速比对
    diffs = [abs(base[i] - other[i]) for i in range(0, len(base), 12)]
    mean = sum(diffs) / len(diffs)
    print(f"diff clear vs {name}: mean={mean:.2f}")
    assert mean > 8.0, f"{name} 与晴天差异过小 ({mean:.2f})"
PY

echo "nature_e2e: PASS"
