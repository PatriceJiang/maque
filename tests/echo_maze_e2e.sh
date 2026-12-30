#!/usr/bin/env bash
# 回声盲道（games/echo-maze）端到端：
#   ① Node 纯逻辑/合成单测 + 生成器确定性（重跑生成物 hash 一致）；
#   ② 首页加载/截图/prefab 结构 + 像素断言；
#   ③ 首页帮助/静音/选关/回首页/退出（真实键鼠 sim）+ 帮助覆盖层截图 + 关卡 3 鼠标选关；
#   ④ 人工输入：移动/转向/平移/轻中重蓄力/鼠标蓄力（日志 + 像素）+ 音频抓取（非静音/立体声/回声能量）；
#   ⑤ 三关 bot 通关：回声地标（门/钥匙/轻重/二阶）、通关日志、终局 3D 截图与像素结构、level0 确定性；
#   ⑥ 未持钥匙到出口只触发门锁（不结算）；结算按钮点击重开/下一关、Enter 下一关、R 重开、Esc 回菜单。
# 只读依赖 Node（单测/生成器）与 Python 3（像素/音频校验）；缺少则 SKIP(77)。
set -u
. "$(dirname "$0")/maque_python.sh" 2>/dev/null || true
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"

PLAYER="${1:-}"
GDIR="${2:-}"
WORK="${3:-}"
[ -n "$PLAYER" ] && [ -n "$GDIR" ] && [ -n "$WORK" ] || { echo "usage: echo_maze_e2e.sh <maque_player> <games/echo-maze> <workdir>" >&2; exit 2; }
[ -x "$PLAYER" ] || { echo "echo_maze_e2e: skip（缺 maque_player: $PLAYER）"; exit 77; }
[ -f "$GDIR/game.scn" ] && [ -f "$GDIR/menu.scn" ] || { echo "echo_maze_e2e: skip（缺游戏目录 $GDIR）"; exit 77; }
if [ -z "${PY:-}" ]; then
    for c in python3 python; do command -v "$c" >/dev/null 2>&1 && "$c" -c 'import sys' >/dev/null 2>&1 && { PY="$c"; break; }; done
fi
if [ -z "${PY:-}" ]; then echo "echo_maze_e2e: skip（需要 Python 3 做像素/音频校验）"; exit 77; fi
if ! command -v node >/dev/null 2>&1; then echo "echo_maze_e2e: skip（需要 node 做逻辑单测/生成器校验）"; exit 77; fi

REPO_ROOT="$(cd "$GDIR/../.." && pwd)"
cd "$REPO_ROOT" || exit 77
rm -rf "$WORK"; mkdir -p "$WORK" || exit 77

export MAQUE_HEADLESS=1
export MAQUE_STORAGE=mem://
export MAQUE_WINDOW=0x0
unset MAQUE_SIM MAQUE_SIM_CLICK MAQUE_SHOT MAQUE_SHOT_FRAME MAQUE_SHOT_SEQ MAQUE_SHOT_FRAMES \
      MAQUE_SHOT_EVERY MAQUE_SHOT_COUNT MAQUE_MAX_FRAMES MAQUE_PRESENT MAQUE_CAPTURE MAQUE_KEEP_OPEN \
      MAQUE_AUDIO MAQUE_AUDIO_CAPTURE MAQUE_ECHO_BOT MAQUE_ECHO_MUTE MAQUE_ECHO_LEVEL \
      MAQUE_RENDER3D_INFO MAQUE_HITS DISPLAY WAYLAND_DISPLAY MAQUE_MUTE 2>/dev/null || true

fail() { echo "echo_maze_e2e: FAIL $*" >&2; exit 1; }
skip() { echo "echo_maze_e2e: skip（$*）"; exit 77; }
no_script_err() {
    local name="$1"
    if grep -qE 'update_failed|script update failed|on_start failed|exception:|TypeError|Assertion failed|prefab not found|cyclic prefab|unknown component|bad package manifest|实体重名' "$WORK/$name.log" "$WORK/$name.err" 2>/dev/null; then
        tail -30 "$WORK/$name.log" >&2
        tail -30 "$WORK/$name.err" >&2
        fail "$name 出现脚本/运行期错误"
    fi
}
run_ok() {
    local name="$1"; shift
    timeout 300 "$@" >"$WORK/$name.log" 2>"$WORK/$name.err" || { cat "$WORK/$name.log" "$WORK/$name.err" >&2; fail "$name 运行失败"; }
    no_script_err "$name"
}

# 像素断言脚本（P6 PPM；纯标准库）
cat > "$WORK/px.py" <<'PY'
import sys
def read_ppm(p):
    d = open(p, 'rb').read()
    parts = d.split(b'\n', 3)
    assert parts[0].strip() == b'P6', 'not P6 PPM'
    w, h = map(int, parts[1].split()); mx = int(parts[2]); px = parts[3]
    assert mx == 255 and len(px) == w * h * 3, f'bad PPM {w}x{h} len={len(px)}'
    return w, h, px
def stats(p, x0=0, x1=None, y0=0, y1=None):
    w, h, px = read_ppm(p); x1 = x1 or w; y1 = y1 or h
    s = 0.0; n = 0; nd = 0; br = 0; cols = set(); warm = 0; teal = 0
    for y in range(y0, y1, 2):
        for x in range(x0, x1, 2):
            o = (y * w + x) * 3; r, g, b = px[o], px[o + 1], px[o + 2]
            lum = 0.2126 * r + 0.7152 * g + 0.0722 * b; s += lum; n += 1
            if lum > 25: nd += 1
            if lum > 70: br += 1
            cols.add((r >> 4, g >> 4, b >> 4))
            if r > 130 and g > 80 and b < 110 and r > g + 20: warm += 1
            if g > 100 and b > 90 and r < 120 and g > r + 30: teal += 1
    return dict(w=w, h=h, mean=s / n, nd=nd / n, br=br / n, cols=len(cols), warm=warm, teal=teal)
mode, path = sys.argv[1], sys.argv[2]
mode_short = mode.split(':')[0]
s = stats(path)
w, h, px = read_ppm(path)
assert w == 1280 and h == 720, f'{mode}: unexpected size {w}x{h}'
if mode_short == 'menu':
    assert 5 < s['mean'] < 45 and s['nd'] > 0.05 and s['br'] > 0.015, s
    assert s['cols'] > 50 and s['warm'] > 400, s
elif mode_short == 'help':
    assert s['nd'] > 0.02 and s['br'] > 0.012 and s['cols'] > 40, s
    assert s['warm'] > 150 and s['teal'] > 150, s
elif mode_short == 'play':
    assert s['mean'] < 16, f'play screen too bright: {s}'
    assert s['nd'] < 0.07, f'play screen not mostly black: {s}'
    assert 0.004 < s['br'] < 0.06, s
    assert s['cols'] > 20 and s['warm'] > 300, s
elif mode_short == 'play_touch':
    assert s['mean'] < 22, f'touch play screen too bright: {s}'
    assert 0.012 < s['nd'] < 0.10 and 0.012 < s['br'] < 0.08, s
    assert s['cols'] > 30 and s['warm'] > 600, s
elif mode_short == 'debug_scene':
    assert s['mean'] > 35 and s['nd'] > 0.40 and s['br'] > 0.20, s
    assert s['cols'] > 100 and s['warm'] > 1000, s
elif mode_short == 'debug_overview':
    assert s['mean'] > 12 and s['nd'] > 0.15 and s['cols'] > 100 and s['warm'] > 800, s
elif mode_short in ('reveal0', 'reveal1', 'reveal2'):
    card = stats(path, 0, 420, 0, 720)
    scene = stats(path, 440, 1280, 0, 720)
    assert s['mean'] > 15 and s['nd'] > 0.20 and s['cols'] > 140, (mode, s)
    assert card['cols'] > 40 and card['nd'] > 0.05, (mode, 'card', card)
    assert scene['mean'] > 14 and scene['nd'] > 0.25 and scene['cols'] > 100, (mode, 'scene', scene)
elif mode_short == 'reveal_any':
    assert s['mean'] > 15 and s['nd'] > 0.20 and s['cols'] > 140, (mode, s)
else:
    raise SystemExit('unknown pixel mode ' + mode)
print(f"  px {mode}: mean={s['mean']:.1f} nd={s['nd']:.3f} br={s['br']:.3f} cols={s['cols']} warm={s['warm']} teal={s['teal']}")
PY
px() { "$PY" "$WORK/px.py" "$@" || fail "像素断言失败: $*"; }

# ---------- ① Node 单测 + 生成器确定性 ----------
node "$GDIR/tests/echo_model.test.mjs" >"$WORK/node.log" 2>&1 || { cat "$WORK/node.log" >&2; fail "Node 单测失败"; }
grep -q "echo_model.test: PASS" "$WORK/node.log" || { cat "$WORK/node.log"; fail "Node 单测未输出 PASS"; }
gen_hash() {
    "$PY" - "$GDIR" <<'PY'
import sys, os, glob, hashlib
root = sys.argv[1]
files = [os.path.join(root, p) for p in ('scripts/gen/config.js', 'game.scn', 'menu.scn')]
files += sorted(glob.glob(os.path.join(root, 'prefabs', '*.prefab.json')))
files += sorted(glob.glob(os.path.join(root, 'assets', 'tex', '*.png')))
h = hashlib.sha256()
for f in files:
    h.update(os.path.relpath(f, root).replace(os.sep, '/').encode())
    h.update(open(f, 'rb').read())
print(h.hexdigest())
PY
}
H0="$(gen_hash)"
node "$GDIR/tools/gen_world.mjs" >"$WORK/gen.log" 2>&1 || { cat "$WORK/gen.log" >&2; fail "生成器运行失败"; }
H1="$(gen_hash)"
[ "$H0" = "$H1" ] || { cat "$WORK/gen.log"; fail "生成器重跑后 hash 变化（不确定）：$H0 -> $H1"; }
echo "echo_maze_e2e: ① Node 单测 PASS + 生成器确定性 OK（$(grep -c '' "$WORK/node.log") 行，hash ${H0:0:12}）"

# ---------- ② 首页加载 / 截图 / prefab 结构 ----------
run_ok menu "$PLAYER" --shot "$WORK/menu.ppm" --shot-frame 24 --frames 25 "$GDIR/menu.scn"
grep -q "echo_menu: ready levels=3" "$WORK/menu.log" || { cat "$WORK/menu.log"; fail "首页脚本未 ready"; }
grep -q "runtime: shot '" "$WORK/menu.log" || fail "首页截图未写出"
[ -s "$WORK/menu.ppm" ] || fail "首页截图为空"
px menu "$WORK/menu.ppm"
for i in 0 1 2; do
    grep -q "\"name\": \"level_$i\"" "$GDIR/game.scn" || fail "game.scn 缺关卡壳 level_$i"
done
[ "$(grep -c '"type": "scn.PrefabInstance"' "$GDIR/game.scn")" -eq 3 ] || fail "game.scn 应恰好引用 3 个 prefab 壳"
for id in storage old_store garage; do
    P="$GDIR/prefabs/level_$id.prefab.json"
    [ -f "$P" ] || fail "缺 prefab level_$id"
    grep -q "\"source\": \"prefabs/level_$id.prefab.json\"" "$GDIR/game.scn" || fail "game.scn 未引用 level_$id"
    grep -q '"type": "render.Light"' "$P" || fail "prefab level_$id 缺灯光"
    grep -q '"name": "l[0-9]_avatar"' "$P" || fail "prefab level_$id 缺玩家化身"
    grep -q '"name": "l[0-9]_trail_' "$P" || fail "prefab level_$id 缺轨迹点"
    grep -q '"name": "l[0-9]_exit_sign"' "$P" || fail "prefab level_$id 缺出口牌"
done
if grep -qE '"name": "l0_(wall|floor|plinth|avatar)_' "$GDIR/game.scn"; then fail "game.scn 不应内联迷宫几何"; fi
[ ! -s "$GDIR/assets/audio" ] 2>/dev/null || fail "不应存在音频资产目录"
echo "echo_maze_e2e: ② 首页加载 + 截图 + prefab 引用/灯光/化身/轨迹结构 OK"

# ---------- ③ 首页流程 / 帮助 / 静音 / 选关 ----------
run_ok menu_flow env MAQUE_SIM="$GDIR/sims/menu_help.sim.json" "$PLAYER" --frames 230 "$GDIR/menu.scn"
grep -q "echo_menu: help open" "$WORK/menu_flow.log" || fail "首页帮助未打开"
[ "$(grep -c 'echo_menu: help open' "$WORK/menu_flow.log")" -eq 2 ] || fail "首页帮助应打开 2 次"
[ "$(grep -c 'echo_menu: help close' "$WORK/menu_flow.log")" -eq 2 ] || fail "首页帮助应关闭 2 次（点击 + Esc）"
grep -q "echo_menu: mute on" "$WORK/menu_flow.log" || fail "首页 M 静音未生效"
grep -q "echo_menu: mute off" "$WORK/menu_flow.log" || fail "首页 M 取消静音未生效"
grep -q "echo_menu: start level=0 id=storage" "$WORK/menu_flow.log" || fail "首页点击未进入第 1 关"
grep -q "echo: ready level=0 id=storage task=exit" "$WORK/menu_flow.log" || fail "game.scn 未就绪"
grep -q "echo: exit to menu" "$WORK/menu_flow.log" || fail "对局 Esc 未回首页"
[ "$(grep -c 'echo_menu: ready levels=3' "$WORK/menu_flow.log")" -ge 2 ] || fail "返回首页后脚本未重载"
grep -q "echo_menu: quit" "$WORK/menu_flow.log" || fail "首页 ESC 未退出"
grep -q "quit=1" "$WORK/menu_flow.log" || fail "未以 quit=1 收尾"
run_ok menu_help_shot env MAQUE_SIM="$GDIR/sims/menu_help_shot.sim.json" "$PLAYER" --shot "$WORK/help.ppm" --shot-frame 24 --frames 25 "$GDIR/menu.scn"
grep -q "echo_menu: help open" "$WORK/menu_help_shot.log" || fail "首页帮助未打开（截图）"
px help "$WORK/help.ppm"
run_ok game_help_shot env MAQUE_ECHO_LEVEL=0 MAQUE_SIM="$GDIR/sims/game_help_shot.sim.json" "$PLAYER" --shot "$WORK/help_game.ppm" --shot-frame 24 --frames 25 "$GDIR/game.scn"
grep -q "echo: help open" "$WORK/game_help_shot.log" || fail "对局内 H 未打开帮助"
px help "$WORK/help_game.ppm"
run_ok menu_l2 env MAQUE_SIM="$GDIR/sims/menu_level2.sim.json" "$PLAYER" --frames 120 "$GDIR/menu.scn"
grep -q "echo_menu: start level=2 id=garage" "$WORK/menu_l2.log" || fail "点击未选中第 3 关"
grep -q "echo: ready level=2 id=garage task=exit" "$WORK/menu_l2.log" || fail "第 3 关未启动"
echo "echo_maze_e2e: ③ 首页帮助/静音/选关/回首页/退出 + 帮助截图 OK"

# ---------- ④ 人工输入 + 音频抓取 + 游戏内黑屏状态截图 ----------
run_ok human env MAQUE_ECHO_LEVEL=0 MAQUE_AUDIO_CAPTURE="$WORK/human.wav" MAQUE_SIM="$GDIR/sims/human_tap_turn.sim.json" "$PLAYER" --frames 330 "$GDIR/game.scn"
grep -qE "echo: tap n=1 at=1\.50,2\.06 power=0\.823 zone=heavy range=8\.29" "$WORK/human.log" || { grep 'echo: tap' "$WORK/human.log" >&2; fail "第 1 次重敲日志不符（W 前进/空格蓄力）"; }
grep -qE "echo: tap n=2 at=1\.69,1\.86 power=0\.337 zone=light range=4\.69" "$WORK/human.log" || { grep 'echo: tap' "$WORK/human.log" >&2; fail "第 2 次轻敲日志不符（Q 转向 + A 平移）"; }
grep -qE "echo: tap n=3 at=1\.40,1\.66 power=0\.823 zone=heavy range=8\.29" "$WORK/human.log" || { grep 'echo: tap' "$WORK/human.log" >&2; fail "第 3 次鼠标蓄力重敲日志不符（E/D/S 移动）"; }
grep -q "audio capture done" "$WORK/human.log" || fail "音频抓取未完成"
[ -s "$WORK/human.wav" ] || fail "音频抓取文件为空"
"$PY" - "$WORK/human.wav" <<'PY' || fail "音频抓取校验失败"
import sys, wave, struct, math
w = wave.open(sys.argv[1], 'rb'); n = w.getnframes(); ch = w.getnchannels(); rate = w.getframerate(); raw = w.readframes(n); w.close()
assert ch == 2, f'capture channels {ch}'
assert rate == 48000, f'capture rate {rate}'
assert n >= 250000, f'capture too short: {n}'
s = struct.unpack('<%dh' % (len(raw) // 2), raw)
rms = math.sqrt(sum(v * v for v in s) / len(s)) / 32768.0
peak = max(abs(v) for v in s) / 32768.0
clip = sum(1 for v in s if abs(v) >= 32767) / len(s)
assert rms > 0.012, f'capture too quiet rms={rms:.5f}'
assert clip < 0.0005, f'capture clipping too high: {clip:.6f}'
win = rate // 20
L = s[0::2]; R = s[1::2]
def seg(a, b):
    i0 = int(a * rate) // win; i1 = int(b * rate) // win
    vals = []
    for i in range(i0, i1):
        st = i * win
        e = s[st * 2:(st + win) * 2]
        r = math.sqrt(sum(v * v for v in e) / len(e)) / 32768.0
        l2 = L[st:st + win]; r2 = R[st:st + win]
        d = math.sqrt(sum((x - y) ** 2 for x, y in zip(l2, r2)) / win) / 32768.0
        vals.append((r, d))
    rms_avg = math.sqrt(sum(v[0] ** 2 for v in vals) / len(vals))
    return rms_avg, max(v[1] for v in vals)
amb_rms, amb_diff = seg(0.2, 1.2)
t1_rms, t1_diff = seg(1.45, 2.45)
t2_rms, t2_diff = seg(2.75, 3.75)
t3_rms, t3_diff = seg(4.85, 5.45)
print(f"  audio: frames={n} ch={ch} rms={rms:.4f} peak={peak:.3f} clip={clip:.6f}")
print(f"  audio: ambient_rms={amb_rms:.4f} taps_rms=({t1_rms:.3f},{t2_rms:.3f},{t3_rms:.3f}) lr_diff=({t1_diff:.3f},{t2_diff:.3f},{t3_diff:.3f})")
assert t1_rms > amb_rms * 2.0 and t3_rms > amb_rms * 2.0, 'tap energy should dominate ambience'
assert t1_diff > 0.08 and t3_diff > 0.08, 'echoes should be stereo (HRTF panning/ILD/ITD)'
assert t1_diff > amb_diff * 3.0, 'tap stereo image should be much wider than ambient bed'
PY
no_script_err human
run_ok play_shots env MAQUE_ECHO_LEVEL=0 MAQUE_SIM="$GDIR/sims/human_tap_turn.sim.json" "$PLAYER" --shot-seq "$WORK/play_{}.ppm" --shot-frames 90,100,140 --frames 141 "$GDIR/game.scn"
grep -q "shot\[3\]" "$WORK/play_shots.log" || fail "游戏内三帧截图未完成"
for f in 90 100 140; do
    [ -s "$WORK/play_$f.ppm" ] || fail "缺游戏内截图 play_$f.ppm"
    px play "$WORK/play_$f.ppm"
done
cmp -s "$WORK/play_90.ppm" "$WORK/play_100.ppm" && fail "蓄力帧与敲击回声环帧不应逐字节相同"
run_ok touch env MAQUE_ECHO_LEVEL=0 MAQUE_TOUCH_UI=1 MAQUE_SIM="$GDIR/sims/touch_play.sim.json" "$PLAYER" --frames 450 "$GDIR/game.scn"
grep -q "touch=1" "$WORK/touch.log" || fail "触屏模式未生效（ready 日志缺 touch=1）"
grep -qE "echo: tap n=1 at=1\.50,2\.13 power=0\.823 zone=heavy range=8\.29" "$WORK/touch.log" || { grep 'echo: tap' "$WORK/touch.log" >&2; fail "触屏蓄力按钮（前进+重敲）日志不符"; }
grep -qE "echo: tap n=2 at=1\.27,1\.74 power=0\.455 zone=mid" "$WORK/touch.log" || { grep 'echo: tap' "$WORK/touch.log" >&2; fail "触屏方向按钮移动后中敲日志不符"; }
grep -qE "echo: tap n=3 at=1\.27,1\.16 power=0\.720 zone=heavy" "$WORK/touch.log" || { grep 'echo: tap' "$WORK/touch.log" >&2; fail "触屏同时按住方向+蓄力按钮日志不符"; }
[ "$(grep -c 'echo: mute on' "$WORK/touch.log")" -eq 1 ] && [ "$(grep -c 'echo: mute off' "$WORK/touch.log")" -eq 1 ] || fail "触屏声音按钮未切换静音"
[ "$(grep -c 'echo: help open' "$WORK/touch.log")" -eq 1 ] && [ "$(grep -c 'echo: help close' "$WORK/touch.log")" -eq 1 ] || fail "触屏帮助按钮开/关失败"
[ "$(grep -c 'echo: debug view=1' "$WORK/touch.log")" -eq 1 ] && [ "$(grep -c 'echo: debug view=2' "$WORK/touch.log")" -eq 1 ] && [ "$(grep -c 'echo: debug view=0' "$WORK/touch.log")" -eq 1 ] || fail "触屏调试按钮未按 场景→俯瞰→黑幕 循环"
run_ok touch_shot env MAQUE_ECHO_LEVEL=0 MAQUE_TOUCH_UI=1 MAQUE_SIM="$GDIR/sims/touch_play.sim.json" "$PLAYER" --shot "$WORK/touch_charge.ppm" --shot-frame 90 --frames 91 "$GDIR/game.scn"
px play_touch "$WORK/touch_charge.ppm"
run_ok debug_views env MAQUE_ECHO_LEVEL=0 MAQUE_SIM="$GDIR/sims/debug_view.sim.json" "$PLAYER" --shot-seq "$WORK/dbg_{}.ppm" --shot-frames 20,45,80 --frames 81 "$GDIR/game.scn"
[ "$(grep -c 'echo: debug view=1' "$WORK/debug_views.log")" -eq 1 ] && [ "$(grep -c 'echo: debug view=2' "$WORK/debug_views.log")" -eq 1 ] && [ "$(grep -c 'echo: debug view=0' "$WORK/debug_views.log")" -eq 1 ] || fail "V 键调试视角未按 场景→俯瞰→黑幕 循环"
px debug_scene "$WORK/dbg_20.ppm"
px debug_overview "$WORK/dbg_45.ppm"
px play "$WORK/dbg_80.ppm"
echo "echo_maze_e2e: ④ 人工移动/转向/平移/轻中重/鼠标蓄力 + 回声音频抓取 + 黑屏状态截图 OK"

# ---------- ⑤ 三关 bot 通关 + 终局 3D 截图 ----------
run_ok bot0 env MAQUE_ECHO_LEVEL=0 MAQUE_ECHO_BOT=1 "$PLAYER" --shot "$WORK/reveal0.ppm" --shot-frame 1260 --frames 1261 "$GDIR/game.scn"
grep -q "echo: bot enabled" "$WORK/bot0.log" || fail "level0 bot 未启用"
grep -qE "echo: ready level=0 id=storage task=exit grid=9x9 bot=1" "$WORK/bot0.log" || fail "level0 未就绪"
grep -qE "echo: tap n=[0-9]+ .*zone=light" "$WORK/bot0.log" || fail "level0 未出现轻敲"
grep -qE "echo: tap n=[0-9]+ .*zone=mid" "$WORK/bot0.log" || fail "level0 未出现中敲"
grep -qE "echo: tap n=[0-9]+ .*zone=heavy" "$WORK/bot0.log" || fail "level0 未出现重敲"
grep -qE "echo: tap n=[0-9]+ .*special=door" "$WORK/bot0.log" || fail "level0 未听到出口门回声"
grep -qE "echo: complete level=0 id=storage task=exit .*grade=[SAB]" "$WORK/bot0.log" || fail "level0 未通关"
grep -q "echo: reveal level=0 result=1" "$WORK/bot0.log" || fail "level0 未进入终局 3D 揭示"
px reveal0 "$WORK/reveal0.ppm"
run_ok bot0_det env MAQUE_ECHO_LEVEL=0 MAQUE_ECHO_BOT=1 "$PLAYER" --frames 1261 "$GDIR/game.scn"
grep '^\[game\] echo:' "$WORK/bot0.log" > "$WORK/det_a.txt"
grep '^\[game\] echo:' "$WORK/bot0_det.log" > "$WORK/det_b.txt"
diff -u "$WORK/det_a.txt" "$WORK/det_b.txt" >"$WORK/det.diff" || { cat "$WORK/det.diff" | head -30 >&2; fail "level0 两次运行日志不一致（非确定性）"; }
[ "$(grep -c '' "$WORK/det_a.txt")" -gt 10 ] || fail "确定性日志行数过少"

run_ok bot1 env MAQUE_ECHO_LEVEL=1 MAQUE_ECHO_BOT=1 "$PLAYER" --shot "$WORK/reveal1.ppm" --shot-frame 1650 --frames 1651 "$GDIR/game.scn"
grep -qE "echo: ready level=1 id=old_store task=key_exit grid=11x9 bot=1" "$WORK/bot1.log" || fail "level1 未就绪"
grep -qE "echo: tap n=[0-9]+ .*special=key" "$WORK/bot1.log" || fail "level1 未听到钥匙回声"
grep -qE "echo: pick key cell=[0-9]+,[0-9]+" "$WORK/bot1.log" || fail "level1 未拾取钥匙"
if grep -q "exit locked" "$WORK/bot1.log"; then fail "level1 bot 不应先撞锁着的门"; fi
grep -qE "echo: complete level=1 id=old_store task=key_exit .*grade=[SAB]" "$WORK/bot1.log" || fail "level1 未通关"
grep -q "echo: reveal level=1 result=1" "$WORK/bot1.log" || fail "level1 未进入终局揭示"
px reveal1 "$WORK/reveal1.ppm"

run_ok bot2 env MAQUE_ECHO_LEVEL=2 MAQUE_ECHO_BOT=1 "$PLAYER" --shot "$WORK/reveal2.ppm" --shot-frame 3200 --frames 3201 "$GDIR/game.scn"
grep -qE "echo: ready level=2 id=garage task=exit grid=13x11 bot=1" "$WORK/bot2.log" || fail "level2 未就绪"
grep -qE "echo: tap n=[0-9]+ .*special=door" "$WORK/bot2.log" || fail "level2 未听到出口门回声"
if grep -q "pick key" "$WORK/bot2.log"; then fail "level2 无钥匙任务不应出现 pick key"; fi
grep -qE "echo: complete level=2 id=garage task=exit .*grade=[SAB]" "$WORK/bot2.log" || fail "level2 未通关"
grep -q "echo: reveal level=2 result=1" "$WORK/bot2.log" || fail "level2 未进入终局揭示"
px reveal2 "$WORK/reveal2.ppm"
cmp -s "$WORK/reveal0.ppm" "$WORK/reveal1.ppm" && fail "level0/level1 终局画面不应相同"
cmp -s "$WORK/reveal1.ppm" "$WORK/reveal2.ppm" && fail "level1/level2 终局画面不应相同"

run_ok locked env MAQUE_ECHO_LEVEL=1 MAQUE_SIM="$GDIR/sims/locked_exit.sim.json" "$PLAYER" --frames 1050 "$GDIR/game.scn"
[ "$(grep -c 'echo: exit locked' "$WORK/locked.log")" -eq 1 ] || { grep 'echo:' "$WORK/locked.log" | tail -10 >&2; fail "未持钥匙到出口应恰好触发一次门锁"; }
if grep -q "echo: pick key" "$WORK/locked.log"; then fail "locked_exit 路线不应拾取钥匙"; fi
if grep -q "echo: complete" "$WORK/locked.log"; then fail "未持钥匙不应通关"; fi
echo "echo_maze_e2e: ⑤ 三关 bot 通关（门/钥匙回声、终局 3D、确定性）+ 无钥匙门锁分支 OK"

# ---------- ⑥ 结算按钮 / 下一关 / 重开 / 回菜单 ----------
run_ok res_restart env MAQUE_ECHO_BOT=1 MAQUE_SIM="$GDIR/sims/result_restart.sim.json" "$PLAYER" --frames 1320 "$GDIR/game.scn"
[ "$(grep -c 'echo: ready level=0 id=storage task=exit grid=9x9 bot=1' "$WORK/res_restart.log")" -eq 2 ] || fail "点击结算「再来一次」未重开本关"
grep -q "echo: restart level=0" "$WORK/res_restart.log" || fail "未记录点击重开"
run_ok res_chain env MAQUE_ECHO_BOT=1 MAQUE_SIM="$GDIR/sims/result_chain.sim.json" "$PLAYER" --frames 2960 "$GDIR/game.scn"
for pat in \
    "echo: ready level=0 id=storage task=exit grid=9x9 bot=1" \
    "echo: complete level=0 id=storage task=exit" \
    "echo: next level=1" \
    "echo: ready level=1 id=old_store task=key_exit grid=11x9 bot=1" \
    "echo: complete level=1 id=old_store task=key_exit" \
    "echo: next level=2" \
    "echo: ready level=2 id=garage task=exit grid=13x11 bot=1" \
    "echo: restart level=2" \
    "echo: exit to menu" \
    "echo_menu: ready levels=3"; do
    grep -q "$pat" "$WORK/res_chain.log" || { grep -E "echo:|echo_menu" "$WORK/res_chain.log" | tail -20 >&2; fail "结算链路缺日志: $pat"; }
done
[ "$(grep -c 'echo: ready level=2 id=garage task=exit grid=13x11 bot=1' "$WORK/res_chain.log")" -eq 2 ] || fail "level2 重开后 ready 次数不对"
echo "echo_maze_e2e: ⑥ 结算按钮点击（重开/下一关）+ Enter 下一关 + R 重开 + Esc 回菜单 OK"

echo "echo_maze_e2e: PASS（单测/生成器/首页/帮助/人工输入/回声音频/三关通关/终局3D/门锁/结算链）"
