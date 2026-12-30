#!/usr/bin/env bash
# MQM v1 geometry showcase e2e (scenes/runtime_model/geometry_showcase.scn):
#   ① loads models/geometry_showcase.mqm (bevel+cut bracket, on stud, gear, shell cup,
#      revolve accent, extrude2d hole plate, loft finial, sweep arch, mirror wedge);
#   ② five material buckets under the "showcase" group, five uploaded meshes, one model;
#   ③ the showcase renders with visible orange/teal/brass regions and a dark sky;
#   ④ two separate runs produce byte-identical screenshots (deterministic).
set -u
. "$(dirname "$0")/maque_python.sh" 2>/dev/null || true
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"
PLAYER="$1"; SCN="$2"; WORK="$3"

_mq_is_windows() { case "$(uname -s 2>/dev/null || echo unknown)" in MINGW*|MSYS*|CYGWIN*) return 0 ;; *) return 1 ;; esac; }
if ! _mq_is_windows && [ -z "${DISPLAY:-}" ] && [ -z "${WAYLAND_DISPLAY:-}" ]; then
    echo "runtime_model_geometry_e2e: skip（无显示环境）"
    exit 77
fi
[ -f "$SCN" ] || { echo "runtime_model_geometry_e2e: skip（缺 $SCN）"; exit 77; }
fail() { echo "runtime_model_geometry_e2e: FAIL $*" >&2; exit 1; }

rm -rf "$WORK"; mkdir -p "$WORK"
unset MAQUE_HEADLESS MAQUE_PRESENT MAQUE_CAPTURE MAQUE_CAPTURE_WGPU MAQUE_CAPTURE_FRAMES \
      MAQUE_MAX_FRAMES MAQUE_IMGUI MAQUE_SHOT MAQUE_SHOT_SEQ MAQUE_ENV_IBL MAQUE_RENDER3D_INFO \
      MAQUE_SHADOW 2>/dev/null || true
export MAQUE_WINDOW=0x0

no_pipeline_error() {
    if grep -qiE 'validation|WGSL|pipeline.*error|shader.*error' "$1"; then
        cat "$1"; fail "$2 shader/管线错误"
    fi
}

# ---- ①② base run ----
timeout 90 "$PLAYER" --shot "$WORK/geo.ppm" --shot-frame 4 --frames 5 "$SCN" >"$WORK/geo.txt" 2>&1 \
    || { cat "$WORK/geo.txt"; fail "geometry showcase 渲染失败"; }
grep -q "runtime: shot" "$WORK/geo.txt" || { cat "$WORK/geo.txt"; fail "截图未写出"; }
no_pipeline_error "$WORK/geo.txt" geometry
grep -q "FAIL" "$WORK/geo.txt" && { cat "$WORK/geo.txt"; fail "probe 报告失败"; }
grep -q "model loaded handle=1 'geometry_showcase' from '/models/geometry_showcase.mqm' parts=5 groups=1 materials=5" "$WORK/geo.txt" \
    || { cat "$WORK/geo.txt"; fail "showcase 编译统计不符"; }
grep -q "loaded h=1 parts=5 mats=5 list=showcase/armor:armor:0,showcase/brass:brass:1,showcase/lens:lens:2,showcase/teal:teal:3,showcase/ivory:ivory:4" "$WORK/geo.txt" \
    || { cat "$WORK/geo.txt"; fail "showcase 桶/材质/索引不符"; }
grep -qE "instance h=1 root=[0-9]+ leaves=5 group=[0-9]+ root_of_group=[0-9]+" "$WORK/geo.txt" \
    || { cat "$WORK/geo.txt"; fail "showcase 实例化/分组查询不符"; }
n_upload=$(grep -c "runtime: mesh_upload handle=" "$WORK/geo.txt" || true)
[ "$n_upload" -eq 5 ] || { cat "$WORK/geo.txt"; fail "mesh_upload 次数=$n_upload（期望 5 个材质桶）"; }

# ---- ④ determinism ----
timeout 90 "$PLAYER" --shot "$WORK/geo2.ppm" --shot-frame 4 --frames 5 "$SCN" >"$WORK/geo2.txt" 2>&1 \
    || { cat "$WORK/geo2.txt"; fail "二次渲染失败"; }
cmp -s "$WORK/geo.ppm" "$WORK/geo2.ppm" || fail "两次渲染不一致（非确定性）"

# ---- ③ pixel structure ----
"$PY" - "$WORK" <<'PY' || exit 1
import sys
from pathlib import Path

work = Path(sys.argv[1])
d = (work / "geo.ppm").read_bytes()
magic, dims, _max, px = d.split(b'\n', 3)
assert magic == b'P6', magic
w, h = map(int, dims.split())
assert (w, h) == (960, 540), (w, h)


def rgb(x, y):
    i = (y * w + x) * 3
    return px[i], px[i + 1], px[i + 2]


bg = rgb(10, 10)
ground = rgb(480, 500)
fg = warm = teal = brass = 0
for y in range(h):
    for x in range(w):
        r, g, b = rgb(x, y)
        if abs(r - bg[0]) + abs(g - bg[1]) + abs(b - bg[2]) > 25:
            fg += 1
        if r > 130 and r > g * 1.5 and g > b * 1.3:
            warm += 1
        if g > r * 1.25 and g > b * 1.05 and g > 50:
            teal += 1
        if r > 80 and g > 55 and r > g * 1.15 and g > b * 1.6:
            brass += 1

assert sum(bg) < 120, ("天空应偏暗", bg)
assert sum(ground) > 300, ("地面应被照亮", ground)
assert fg > 150000, ("非背景像素过少", fg)
assert warm > 1200, ("橙色 revolve accent 区域过少", warm)
assert teal > 1000, ("teal shell/sweep 区域过少", teal)
assert brass > 4000, ("黄铜 gear/stud 区域过少", brass)
print(f"runtime_model_geometry_e2e: pixels PASS fg={fg} warm={warm} teal={teal} brass={brass}")
PY

echo "runtime_model_geometry_e2e: PASS"
