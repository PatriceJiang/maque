#!/usr/bin/env bash
# scenes/road end-to-end smoke / regression:
#   - the runtime-built street set assembles from JS (no texture/model load errors)
#   - the 1898x908 render is deterministic across two runs
#   - 3D semantic color checks (sky, roof, lawn, sheet, rubble) + HUD panel/card checks
#   - simulated keyboard 2 switches the hotbar to Cutter, touching only the hotbar
#   - ROAD_PHOTO=1 hides the HUD/M7 overlay without changing the 3D frame
set -u
. "$(dirname "$0")/maque_python.sh" 2>/dev/null || true
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"
PLAYER="$1"
SCN="$2"
WORK="$3"
REPO="$(cd "$(dirname "$SCN")/../.." && pwd)"

_mq_is_windows() { case "$(uname -s 2>/dev/null || echo unknown)" in MINGW*|MSYS*|CYGWIN*) return 0 ;; *) return 1 ;; esac; }
if ! _mq_is_windows && [ -z "${DISPLAY:-}" ] && [ -z "${WAYLAND_DISPLAY:-}" ]; then
    echo "road_scene_e2e: skip (no display)"
    exit 77
fi
[ -f "$SCN" ] || { echo "road_scene_e2e: skip (missing $SCN)"; exit 77; }
for f in textures/grass.png textures/leaves.png textures/keep_back.png textures/stop_sign.png \
         textures/street_sign.png textures/hardware_sign.png textures/gun_label.png \
         ui/hud_1.png ui/hud_2.png ui/hud_3.png ui/hud_4.png ui/m7.png sky/clouds.png; do
    [ -f "$REPO/scenes/road/$f" ] || { echo "road_scene_e2e: skip (missing scenes/road/$f)"; exit 77; }
done

fail() { echo "road_scene_e2e: FAIL $*" >&2; exit 1; }
rm -rf "$WORK"; mkdir -p "$WORK"
unset MAQUE_SIM MAQUE_SIM_CLICK ROAD_PHOTO ROAD_HUD ROAD_SELECT MAQUE_SHOT MAQUE_SHOT_FRAME \
      MAQUE_SHOT_SEQ MAQUE_SHOT_FRAMES MAQUE_PRESENT MAQUE_CAPTURE MAQUE_RENDER3D_INFO 2>/dev/null || true
export MAQUE_WINDOW=0x0 MAQUE_AUDIO=off

run_shot() { # <name> <frames> <shot_frame or -> [env assignments ignored here]
    local name="$1" frames="$2" frame="$3"
    if [ "$frame" = "-" ]; then
        timeout 240 "$PLAYER" --shot "$WORK/$name.ppm" --frames "$frames" "$SCN" >"$WORK/$name.txt" 2>&1
    else
        timeout 240 "$PLAYER" --shot "$WORK/$name.ppm" --shot-frame "$frame" --frames "$frames" "$SCN" >"$WORK/$name.txt" 2>&1
    fi
}

run_shot a 2 - || { cat "$WORK/a.txt"; fail "default scene render failed"; }
grep -q "runtime: shot" "$WORK/a.txt" || { cat "$WORK/a.txt"; fail "shot not written"; }
grep -q "road: procedural set built" "$WORK/a.txt" || { cat "$WORK/a.txt"; fail "procedural set did not assemble"; }
! grep -q "texture not found" "$WORK/a.txt" || { grep "not found" "$WORK/a.txt"; fail "missing runtime texture"; }
! grep -q "\[script\] exception" "$WORK/a.txt" || { grep -A4 "exception" "$WORK/a.txt"; fail "script exception"; }
grep -q "mesh_upload handle=" "$WORK/a.txt" || { cat "$WORK/a.txt"; fail "no runtime meshes uploaded"; }

# count batches / verts / tris from the summary line
"$PY" - "$WORK/a.txt" <<'PY' || exit 1
import re, sys
t = open(sys.argv[1], encoding="utf-8", errors="replace").read()
m = re.search(r"road: procedural set built — (\d+) material batches, (\d+) verts, (\d+) tris", t)
assert m, "summary line missing"
batches, verts, tris = map(int, m.groups())
print("road_scene_e2e: batches=%d verts=%d tris=%d" % (batches, verts, tris))
assert batches >= 90, batches
assert verts >= 300000, verts
assert tris >= 150000, tris
assert "material batches" in t
PY

run_shot b 2 - || { cat "$WORK/b.txt"; fail "second render failed"; }
cmp -s "$WORK/a.ppm" "$WORK/b.ppm" || fail "two identical runs differ (non-deterministic)"

# simulated keyboard: '2' -> Cutter hotbar state at frame 3
MAQUE_SIM="$REPO/tests/data/sim/road_tools.sim.json" run_shot c 4 3 || { cat "$WORK/c.txt"; fail "sim input run failed"; }
grep -q "road: tool -> Cutter" "$WORK/c.txt" || { cat "$WORK/c.txt"; fail "key 2 did not select Cutter"; }

# clean capture without HUD
ROAD_PHOTO=1 run_shot d 2 - || { cat "$WORK/d.txt"; fail "photo-mode run failed"; }

"$PY" - "$WORK" <<'PY' || exit 1
import sys, os
work = sys.argv[1]

def read_ppm(path):
    d = open(path, "rb").read()
    magic, dims, mx, px = d.split(b"\n", 3)
    assert magic == b"P6", magic
    w, h = map(int, dims.split())
    assert len(px) >= w * h * 3
    return w, h, px

def rgb(im, x, y):
    w, h, px = im
    i = (y * w + x) * 3
    return px[i], px[i + 1], px[i + 2]

def region_mean(im, x0, y0, x1, y1):
    w, h, px = im
    n = 0
    s = [0, 0, 0]
    for y in range(y0, y1, 3):
        for x in range(x0, x1, 3):
            i = (y * w + x) * 3
            s[0] += px[i]; s[1] += px[i + 1]; s[2] += px[i + 2]
            n += 1
    return [v / (n * 255.0) for v in s]

def region_stats(im, x0, y0, x1, y1):
    w, h, px = im
    n = 0; mean = 0.0; sq = 0.0
    for y in range(y0, y1, 3):
        for x in range(x0, x1, 3):
            i = (y * w + x) * 3
            v = (px[i] + px[i + 1] + px[i + 2]) / (3.0 * 255.0)
            mean += v; sq += v * v; n += 1
    mean /= n
    return mean, (sq / n - mean * mean) ** 0.5

a = read_ppm(os.path.join(work, "a.ppm"))
c = read_ppm(os.path.join(work, "c.ppm"))
d = read_ppm(os.path.join(work, "d.ppm"))
w, h, _ = a
assert (w, h) == (1898, 908), (w, h)

# -- semantic color checks on the default (HUD) frame --
sky = region_mean(a, 560, 0, 980, 50)
assert sky[2] > sky[1] > sky[0], ("sky should be blue", sky)
roof = region_mean(a, 430, 125, 700, 200)
assert roof[0] > roof[1] > roof[2] and roof[0] > 0.35, ("roof should be orange", roof)
lawn = region_mean(a, 55, 470, 330, 520)
assert lawn[1] > lawn[0] * 1.05 and lawn[1] > lawn[2] * 1.3, ("lawn should be green", lawn)
sheet = region_mean(a, 1500, 250, 1750, 460)
assert min(sheet) > 0.33 and (max(sheet) - min(sheet)) < 0.13, ("sheet should be light grey", sheet)
rm, rs = region_stats(a, 0, 560, 1100, 905)
assert 0.12 < rm < 0.52 and rs > 0.10, ("rubble should be mixed/dark", rm, rs)
panel = region_mean(a, 40, 44, 205, 94)
assert max(panel) < 0.30, ("top-left HUD panel should be dark", panel)
card = region_mean(a, 630, 782, 770, 855)
assert card[0] > card[1] * 1.45 and card[0] > 0.35, ("selected Rocket card should be red-orange", card)
stop = region_mean(a, 776, 344, 824, 392)
assert stop[0] > stop[1] * 1.3 and stop[0] > 0.35, ("STOP sign should be red", stop)

# -- Cutter hotbar vs Rocket: only the hotbar band may change --
diff_in = 0; diff_out = 0
for y in range(h):
    for x in range(w):
        i = (y * w + x) * 3
        if a[2][i:i + 3] != c[2][i:i + 3]:
            if 610 <= x <= 1285 and 748 <= y <= 878:
                diff_in += 1
            else:
                diff_out += 1
assert diff_in > 5000, ("hotbar did not change enough", diff_in)
assert diff_out == 0, ("non-hotbar pixels changed when switching tool", diff_out)

# -- HUD off: HUD regions disappear, an untouched 3D patch stays identical --
def count_diff(p, q, x0, y0, x1, y1):
    n = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            i = (y * w + x) * 3
            if p[2][i:i + 3] != q[2][i:i + 3]:
                n += 1
    return n

assert count_diff(a, d, 36, 40, 212, 96) > 4000, "HUD off: top-left panel still visible"
assert count_diff(a, d, 1000, 10, 1350, 340) == 0, "HUD off: central 3D patch changed"
print("road_scene_e2e: PASS (semantic colors, HUD switch, clean capture, 1898x908)")
PY

echo "road_scene_e2e: PASS"
