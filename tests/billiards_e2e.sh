#!/usr/bin/env bash
# MAQUE 8-BALL 端到端（games/billiards，Rapier3D）：
#   ① 首页加载 + 截图（3D 球桌/霓虹招牌/UI）+ prefab 装配（club_room / pool_table_visual）；
#   ② 纯逻辑 Node 单测（8 球规则矩阵 + AI 规划 + 袋口几何，可选 Node）；
#   ③ 首页→游戏→Esc 回首页→帮助开/关→退出（真实键鼠 sim 事件）；
#   ④ 双人对战：点击选模式、双方分别击球；
#   ⑤ 键盘开球 / 鼠标瞄准蓄力击球（固定 sim 断言方向与力度）；
#   ⑥ 音频抓取（背景音乐 + 音效非静音，可跳过无音频构建）；
#   ⑦ 完整双 AI 对局两次：确定性（[game] 日志 + world_trail 一致）、
#      规则事件出现、无 timeout/escape/rejected/脚本异常；
#   ⑧ 关键帧截图（首页/瞄准/蓄力/对局/杆后视角/帮助/结算）+ 像素结构断言；
#   ⑨ 结算面板点击“再来一局”重开。
# 只读依赖 Node（单测）与 Python 3（像素/音频校验）；缺少则 SKIP(77)。
set -u
. "$(dirname "$0")/maque_python.sh" 2>/dev/null || true
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"

PLAYER="${1:-}"
GDIR="${2:-}"
WORK="${3:-}"
[ -n "$PLAYER" ] && [ -n "$GDIR" ] && [ -n "$WORK" ] || { echo "usage: billiards_e2e.sh <maque_player> <games/billiards> <workdir>" >&2; exit 2; }
[ -x "$PLAYER" ] || { echo "billiards_e2e: skip（缺 maque_player: $PLAYER）"; exit 77; }
[ -f "$GDIR/game.scn" ] && [ -f "$GDIR/menu.scn" ] || { echo "billiards_e2e: skip（缺游戏目录 $GDIR）"; exit 77; }
if [ -z "${PY:-}" ]; then
    for c in python3 python; do command -v "$c" >/dev/null 2>&1 && "$c" -c 'import sys' >/dev/null 2>&1 && { PY="$c"; break; }; done
fi
if [ -z "${PY:-}" ]; then echo "billiards_e2e: skip（需要 Python 3 做像素/音频校验）"; exit 77; fi

REPO_ROOT="$(cd "$GDIR/../.." && pwd)"
cd "$REPO_ROOT" || exit 77
rm -rf "$WORK"; mkdir -p "$WORK" || exit 77

export MAQUE_HEADLESS=1
export MAQUE_STORAGE=mem://
export MAQUE_WINDOW=0x0
unset MAQUE_SIM MAQUE_SIM_CLICK MAQUE_SHOT MAQUE_SHOT_FRAME MAQUE_SHOT_SEQ MAQUE_SHOT_FRAMES \
      MAQUE_SHOT_EVERY MAQUE_SHOT_COUNT MAQUE_MAX_FRAMES MAQUE_PRESENT MAQUE_CAPTURE MAQUE_KEEP_OPEN \
      MAQUE_AUDIO MAQUE_AUDIO_CAPTURE MAQUE_BILLIARDS_DEMO MAQUE_BILLIARDS_AUTOPLAY \
      MAQUE_BILLIARDS_MUTE MAQUE_BILLIARDS_TRACE_PHYS DISPLAY WAYLAND_DISPLAY 2>/dev/null || true

fail() { echo "billiards_e2e: FAIL $*" >&2; exit 1; }
skip() { echo "billiards_e2e: skip（$*）"; exit 77; }
no_script_err() {
    local name="$1"
    if grep -qE 'script update failed|update_failed|physics_process_failed|EXC |stack-overflow|Assertion failed|prefab not found|cyclic prefab|prefab nesting too deep|unknown component' "$WORK/$name.log" "$WORK/$name.err" 2>/dev/null; then
        tail -20 "$WORK/$name.log" >&2
        tail -20 "$WORK/$name.err" >&2
        fail "$name 出现脚本/运行期错误"
    fi
}

# ---------- ① 首页截图（顺带确认渲染插件可用）----------
timeout 120 "$PLAYER" --shot "$WORK/menu.ppm" --shot-frame 20 --frames 21 "$GDIR/menu.scn" \
    >"$WORK/menu.log" 2>"$WORK/menu.err"
rc=$?
if [ $rc -ne 0 ]; then
    if grep -q "cannot load renderer plugin" "$WORK/menu.err" "$WORK/menu.log" 2>/dev/null; then
        skip "渲染插件不可用"
    fi
    cat "$WORK/menu.log" "$WORK/menu.err" >&2
    fail "首页加载/截图失败 rc=$rc"
fi
grep -q "billiards_menu: ready" "$WORK/menu.log" || { cat "$WORK/menu.log"; fail "首页脚本未 ready"; }
grep -q "runtime: shot '" "$WORK/menu.log" || fail "首页截图未写出"
[ -s "$WORK/menu.ppm" ] || fail "首页截图文件为空"
[ -f "$GDIR/prefabs/club_room.prefab.json" ] || fail "缺少 prefabs/club_room.prefab.json"
[ -f "$GDIR/prefabs/pool_table_visual.prefab.json" ] || fail "缺少 prefabs/pool_table_visual.prefab.json"
grep -q "prefab 'prefabs/club_room.prefab.json' instantiated under entity" "$WORK/menu.log" \
    || { grep -i prefab "$WORK/menu.log" >&2; fail "首页未展开 club_room prefab"; }
grep -q "prefab 'prefabs/pool_table_visual.prefab.json' instantiated under entity" "$WORK/menu.log" \
    || { grep -i prefab "$WORK/menu.log" >&2; fail "首页未展开 pool_table_visual prefab"; }
# 根场景只应引用 prefab，不再内联桌体/房间模型数据；同名节点只存在于 prefab 模板中
grep -q '"type": "scn.PrefabInstance"' "$GDIR/menu.scn" || fail "menu.scn 缺少 scn.PrefabInstance"
grep -q '"type": "scn.PrefabInstance"' "$GDIR/game.scn" || fail "game.scn 缺少 scn.PrefabInstance"
grep -q '"source": "prefabs/club_room.prefab.json"' "$GDIR/menu.scn" || fail "menu.scn 未引用 club_room"
grep -q '"source": "prefabs/club_room.prefab.json"' "$GDIR/game.scn" || fail "game.scn 未引用 club_room"
grep -q '"source": "prefabs/pool_table_visual.prefab.json"' "$GDIR/menu.scn" || fail "menu.scn 未引用 pool_table_visual"
grep -q '"source": "prefabs/pool_table_visual.prefab.json"' "$GDIR/game.scn" || fail "game.scn 未引用 pool_table_visual"
if grep -qE '"name": "(table_cloth|table_wood|room_floor|room_wall|key_light)"' "$GDIR/menu.scn" "$GDIR/game.scn"; then
    fail "menu.scn/game.scn 仍在直接内联房间/桌体/灯光节点"
fi
grep -q '"name": "table_cloth"' "$GDIR/prefabs/pool_table_visual.prefab.json" || fail "pool_table_visual prefab 缺桌体"
grep -q '"name": "room_floor"' "$GDIR/prefabs/club_room.prefab.json" || fail "club_room prefab 缺房间"
grep -q '"name": "key_light"' "$GDIR/prefabs/club_room.prefab.json" || fail "club_room prefab 缺灯光"
no_script_err menu
echo "billiards_e2e: ① 首页加载 + 截图 + prefab 装配 OK"

# ---------- ② 纯逻辑单测（Node）----------
if command -v node >/dev/null 2>&1; then
    if node "$GDIR/tests/rules_and_ai.test.mjs" >"$WORK/node.log" 2>&1; then
        grep -q "rules_and_ai: PASS" "$WORK/node.log" || { cat "$WORK/node.log"; fail "Node 单测未输出 PASS"; }
        echo "billiards_e2e: ② 规则/AI 单测 OK（$(grep -c '' "$WORK/node.log") 行）"
    else
        cat "$WORK/node.log" >&2
        fail "Node 规则/AI 单测失败"
    fi
else
    echo "billiards_e2e: ② 跳过 Node 单测（未安装 node）"
fi

# ---------- ③ 首页完整流程：点击开始→Esc 回首页→帮助开/关→Esc 退出 ----------
MAQUE_SIM="$GDIR/sims/menu_flow.sim.json" timeout 120 "$PLAYER" --frames 150 "$GDIR/menu.scn" \
    >"$WORK/flow.log" 2>"$WORK/flow.err" || { cat "$WORK/flow.log" "$WORK/flow.err" >&2; fail "menu_flow 运行失败"; }
grep -q "billiards_menu: start mode=cpu" "$WORK/flow.log" || fail "点击未进入人机对战"
grep -q "billiards: ready mode=cpu" "$WORK/flow.log" || fail "game.scn 未就绪"
grep -q "billiards: turn side=0 break=1" "$WORK/flow.log" || fail "未进入玩家开球回合"
grep -q "billiards: exit to menu" "$WORK/flow.log" || fail "Esc 未返回首页"
[ "$(grep -c "billiards_menu: ready" "$WORK/flow.log")" -ge 2 ] || fail "返回首页后脚本未重载"
[ "$(grep -c "billiards_menu: help open" "$WORK/flow.log")" -eq 2 ] || fail "帮助面板打开次数不是 2（应打开→点击关闭→再打开）"
grep -q "menu.scn' exited after .*quit=1" "$WORK/flow.log" || fail "退出流程未以 quit=1 收尾"
no_script_err flow
echo "billiards_e2e: ③ 首页→对局→返回→帮助→退出 OK"

# ---------- ④ 双人对战：选第 2 项、双方各击一杆 ----------
MAQUE_SIM="$GDIR/sims/two_player_play.sim.json" timeout 120 "$PLAYER" --frames 500 "$GDIR/menu.scn" \
    >"$WORK/two_p.log" 2>"$WORK/two_p.err" || { cat "$WORK/two_p.log" "$WORK/two_p.err" >&2; fail "双人流程运行失败"; }
grep -q "billiards_menu: start mode=2p" "$WORK/two_p.log" || fail "未进入双人对战"
grep -q "billiards: ready mode=2p" "$WORK/two_p.log" || fail "双人场景未就绪"
grep -q "billiards: shot side=0 .*src=human" "$WORK/two_p.log" || fail "玩家 1 未通过键盘击球"
grep -q "billiards: first_contact" "$WORK/two_p.log" || fail "玩家 1 开球未碰到球"
grep -q "billiards: resolve shooter=0" "$WORK/two_p.log" || fail "开球未结算"
grep -q "billiards: turn side=1 break=0" "$WORK/two_p.log" || fail "开球后未轮到玩家 2"
grep -q "billiards: shot side=1 .*src=human" "$WORK/two_p.log" || fail "玩家 2 未通过键盘击球"
no_script_err two_p
echo "billiards_e2e: ④ 双人对战（选模式 + 双方击球）OK"

# ---------- ⑤ 键盘开球 & 鼠标瞄准蓄力 ----------
MAQUE_SIM="$GDIR/sims/break_keyboard.sim.json" timeout 120 "$PLAYER" --frames 400 "$GDIR/game.scn" \
    >"$WORK/break.log" 2>"$WORK/break.err" || { cat "$WORK/break.log" "$WORK/break.err" >&2; fail "键盘开球运行失败"; }
grep -q "billiards: shot side=0 n=1 power=0.933 speed=5.84 dir=1.000,0.000 src=human" "$WORK/break.log" \
    || { grep -E "billiards: shot" "$WORK/break.log" >&2; fail "键盘蓄力 56 帧的出杆参数不符"; }
grep -q "billiards: resolve shooter=0" "$WORK/break.log" || fail "键盘开球未结算"
no_script_err break

MAQUE_SIM="$GDIR/sims/aim_mouse.sim.json" timeout 120 "$PLAYER" --frames 260 "$GDIR/game.scn" \
    >"$WORK/mouse.log" 2>"$WORK/mouse.err" || { cat "$WORK/mouse.log" "$WORK/mouse.err" >&2; fail "鼠标击球运行失败"; }
grep -q "billiards: shot side=0 n=1 power=0.500 speed=3.48 dir=0.917,0.399 src=human" "$WORK/mouse.log" \
    || { grep -E "billiards: shot" "$WORK/mouse.log" >&2; fail "鼠标瞄准/蓄力 30 帧的出杆参数不符"; }
grep -q "billiards: resolve shooter=0" "$WORK/mouse.log" || fail "鼠标击球未结算"
no_script_err mouse
echo "billiards_e2e: ⑤ 键盘蓄力开球 + 鼠标瞄准击球 OK"

# ---------- ⑥ 关键帧截图（首页/瞄准/蓄力/杆后视角/帮助/对局/结算）----------
timeout 120 "$PLAYER" --shot "$WORK/aim.ppm" --shot-frame 20 --frames 21 "$GDIR/game.scn" \
    >"$WORK/aim.log" 2>"$WORK/aim.err" || fail "对局瞄准截图失败"
no_script_err aim
MAQUE_SIM="$GDIR/sims/aim_charge.sim.json" timeout 120 "$PLAYER" --shot "$WORK/charge.ppm" --shot-frame 55 --frames 56 "$GDIR/game.scn" \
    >"$WORK/charge.log" 2>"$WORK/charge.err" || fail "蓄力截图失败"
no_script_err charge
MAQUE_SIM="$GDIR/sims/cam_aim_view.sim.json" timeout 120 "$PLAYER" --shot "$WORK/aimview.ppm" --shot-frame 50 --frames 51 "$GDIR/game.scn" \
    >"$WORK/aimview.log" 2>"$WORK/aimview.err" || fail "杆后视角截图失败"
grep -q "billiards: camera mode=1" "$WORK/aimview.log" || fail "V 未切换视角"
no_script_err aimview
MAQUE_SIM="$GDIR/sims/menu_help_open.sim.json" timeout 120 "$PLAYER" --shot "$WORK/help.ppm" --shot-frame 15 --frames 16 "$GDIR/menu.scn" \
    >"$WORK/help.log" 2>"$WORK/help.err" || fail "帮助面板截图失败"
grep -q "billiards_menu: help open" "$WORK/help.log" || fail "帮助面板未打开"
no_script_err help
MAQUE_BILLIARDS_DEMO=1 timeout 180 "$PLAYER" --shot-seq "$WORK/demo_{}.ppm" --shot-frames 20,900,3050 --frames 3051 "$GDIR/game.scn" \
    >"$WORK/demo_shots.log" 2>"$WORK/demo_shots.err" || { cat "$WORK/demo_shots.log" "$WORK/demo_shots.err" >&2; fail "对局关键帧批量截图失败"; }
grep -q "billiards: gameover" "$WORK/demo_shots.log" || fail "演示对局在 3051 帧内未结束"
[ -s "$WORK/demo_20.ppm" ] && [ -s "$WORK/demo_900.ppm" ] && [ -s "$WORK/demo_3050.ppm" ] || fail "对局关键帧截图缺失"
no_script_err demo_shots
echo "billiards_e2e: ⑥ 关键帧截图 OK"

# ---------- ⑦ 像素结构断言（PPM）----------
"$PY" - "$WORK" <<'PY' || exit 1
import sys
from pathlib import Path
W = Path(sys.argv[1])

def load(name):
    d = (W / name).read_bytes()
    magic, dims, _mx, px = d.split(b'\n', 3)
    assert magic == b'P6', f'{name}: magic {magic!r}'
    w, h = map(int, dims.split())
    assert w == 1280 and h == 720, f'{name}: size {w}x{h}'
    return w, h, px

def at(w, px, x, y):
    i = (y * w + x) * 3
    return px[i], px[i + 1], px[i + 2]

def stats(name):
    w, h, px = load(name)
    bg = at(w, px, 2, 2)
    n = 0; nonbg = 0; green = 0; bright = 0
    for y in range(0, h, 2):
        for x in range(0, w, 2):
            r, g, b = at(w, px, x, y)
            n += 1
            if abs(r - bg[0]) + abs(g - bg[1]) + abs(b - bg[2]) > 30: nonbg += 1
            if g > r * 1.18 and g > b * 1.02 and g > 55: green += 1
            if max(r, g, b) > 190: bright += 1
    return nonbg / n, green / n, bright / n, bg

def require(name, nonbg_min, green_min, bright_min, green_max=1.0):
    nb, gr, br, _bg = stats(name)
    print(f'billiards_e2e:   {name:15s} nonbg={nb:.3f} green={gr:.3f} bright={br:.3f}')
    assert nb >= nonbg_min, f'{name}: nonbg {nb:.3f} < {nonbg_min}'
    assert gr >= green_min, f'{name}: green {gr:.3f} < {green_min}'
    assert gr <= green_max, f'{name}: green {gr:.3f} > {green_max}'
    assert br >= bright_min, f'{name}: bright {br:.3f} < {bright_min}'

require('menu.ppm', 0.30, 0.020, 0.012)
require('help.ppm', 0.35, 0.0, 0.008, 0.05)
require('aim.ppm', 0.55, 0.140, 0.004)
require('charge.ppm', 0.55, 0.140, 0.004)
require('aimview.ppm', 0.50, 0.250, 0.010)
require('demo_20.ppm', 0.55, 0.140, 0.004)
require('demo_900.ppm', 0.55, 0.120, 0.004)
require('demo_3050.ppm', 0.25, 0.0, 0.004, 0.05)

# 结算面板：四角压暗、中心标题区域有金色亮字
w, h, px = load('demo_3050.ppm')
for x, y in ((8, 8), (w - 8, 8), (8, h - 8)):
    r, g, b = at(w, px, x, y)
    assert r + g + b < 120, f'结算遮罩未压暗角 ({x},{y})=({r},{g},{b})'
gold = 0; total = 0
for y in range(230, 330):
    for x in range(500, 780):
        r, g, b = at(w, px, x, y)
        total += 1
        if r > 150 and g > 110 and r > b + 30: gold += 1
assert gold / total > 0.01, f'结算标题区域金色像素不足 ({gold}/{total})'

# 蓄力画面右下力度条内部应有暖色填充（高于 0%）
w2, h2, p2 = load('charge.ppm')
warm = 0
for y in range(658, 690):
    for x in range(980, 1230):
        r, g, b = at(w2, p2, x, y)
        if r > 170 and g > 110 and r > b + 25: warm += 1
assert warm > 300, f'蓄力条未见填充（warm={warm}）'
print('billiards_e2e: 像素结构断言 PASS')
PY
echo "billiards_e2e: ⑦ 像素结构断言 OK"

# ---------- ⑧ 音频抓取（背景音乐 + 出杆音效；无音频后端则跳过）----------
MAQUE_AUDIO_CAPTURE="$WORK/capture.wav" MAQUE_SIM="$GDIR/sims/menu_flow.sim.json" \
    timeout 120 "$PLAYER" --frames 120 "$GDIR/menu.scn" >"$WORK/audio.log" 2>"$WORK/audio.err" || true
if [ -s "$WORK/capture.wav" ] && grep -q "audio capture done" "$WORK/audio.log"; then
    "$PY" - "$WORK/capture.wav" <<'PY' || exit 1
import sys, wave, struct, math, os
p = sys.argv[1]
w = wave.open(p, 'rb'); n = w.getnframes(); ch = w.getnchannels(); data = w.readframes(n); w.close()
assert n > 10000, f'capture frames too few: {n}'
s = struct.unpack('<%dh' % (len(data) // 2), data)
rms = math.sqrt(sum(v * v for v in s) / max(1, len(s))) / 32768.0
print(f'billiards_e2e: audio capture frames={n} ch={ch} rms={rms:.4f}')
assert ch == 2, f'capture channels {ch}'
assert rms > 0.002, f'capture too quiet rms={rms:.5f}'
PY
    echo "billiards_e2e: ⑧ 音频抓取非静音 OK"
else
    echo "billiards_e2e: ⑧ 跳过音频抓取（当前构建无音频捕获；见 audio.err）"
fi
no_script_err audio

# ---------- ⑨ 完整双 AI 对局两次：确定性 + 规则事件 ----------
run_demo() {  # <name>
    MAQUE_BILLIARDS_DEMO=1 timeout 240 "$PLAYER" --frames 3200 "$GDIR/game.scn" \
        >"$WORK/$1.log" 2>"$WORK/$1.err"
}
run_demo det1 || { cat "$WORK/det1.log" "$WORK/det1.err" >&2; fail "确定性 run1 失败"; }
run_demo det2 || { cat "$WORK/det2.log" "$WORK/det2.err" >&2; fail "确定性 run2 失败"; }
no_script_err det1
no_script_err det2
for f in det1 det2; do
    grep -q "billiards: ready mode=cpu demo=1" "$WORK/$f.log" || fail "$f: 未以 demo 模式启动"
    grep -q "prefab 'prefabs/club_room.prefab.json' instantiated under entity" "$WORK/$f.log" || fail "$f: 未展开 club_room prefab"
    grep -q "prefab 'prefabs/pool_table_visual.prefab.json' instantiated" "$WORK/$f.log" || fail "$f: 未展开 pool_table_visual prefab"
    grep -q "billiards: auto side=0 plan=break" "$WORK/$f.log" || fail "$f: AI 未开球"
    grep -q "billiards: pot ball=" "$WORK/$f.log" || fail "$f: 整局没有任何进球"
    grep -q "billiards: groups p0=" "$WORK/$f.log" || fail "$f: 未发生花色确定"
    grep -q "billiards: gameover winner=[01] reason=eight_" "$WORK/$f.log" || fail "$f: 未在 3200 帧内以 8 号球规则结束"
    if grep -qE "shot timeout|escape ball=|shot rejected|EXC " "$WORK/$f.log"; then
        grep -E "shot timeout|escape ball=|shot rejected|EXC " "$WORK/$f.log" | head -5 >&2
        fail "$f: 出现超时/逃逸/出杆失败"
    fi
done
grep '^\[game\]' "$WORK/det1.log" >"$WORK/det1.game.txt"
grep '^\[game\]' "$WORK/det2.log" >"$WORK/det2.game.txt"
diff -u "$WORK/det1.game.txt" "$WORK/det2.game.txt" >&2 || fail "两次运行的 [game] 日志不一致（确定性）"
T1=$(grep -o 'world_trail=0x[0-9a-f]*' "$WORK/det1.log" | tail -1)
T2=$(grep -o 'world_trail=0x[0-9a-f]*' "$WORK/det2.log" | tail -1)
[ -n "$T1" ] && [ "$T1" = "$T2" ] || fail "两次运行 world_trail 不一致（$T1 vs $T2）"
echo "billiards_e2e: ⑨ 完整对局确定性 OK（$(grep -c 'resolve shooter' "$WORK/det1.log") 次结算，$(grep -o 'gameover.*' "$WORK/det1.log" | head -1)）"

# ---------- ⑩ 结算面板点击“再来一局”----------
MAQUE_BILLIARDS_DEMO=1 MAQUE_SIM="$GDIR/sims/result_retry.sim.json" timeout 180 "$PLAYER" --frames 3040 "$GDIR/game.scn" \
    >"$WORK/retry.log" 2>"$WORK/retry.err" || { cat "$WORK/retry.log" "$WORK/retry.err" >&2; fail "结算重开流程失败"; }
grep -q "billiards: gameover" "$WORK/retry.log" || fail "重开前未结算"
[ "$(grep -c 'billiards: ready mode=cpu demo=1' "$WORK/retry.log")" -ge 2 ] || fail "点击再来一局后未重载对局"
[ "$(grep -c 'auto side=0 plan=break' "$WORK/retry.log")" -ge 2 ] || fail "重开后未开始新一局开球"
no_script_err retry
echo "billiards_e2e: ⑩ 结算面板点击重开 OK"

echo "billiards_e2e: PASS（首页/帮助/双人/键鼠/截图/音频/规则/AI/确定性/重开）"
