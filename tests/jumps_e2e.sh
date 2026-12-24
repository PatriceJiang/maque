#!/usr/bin/env bash
# samples/jumps 端到端测试（微信小游戏《跳一跳》3D 等距复刻，首页/游戏主页面双场景）。
#
#   smoke  <maque_player> <home.scn> <game.scn>
#          首页 → 真实指针/键盘开始 → 游戏主页面（跨场景不残留按下）；
#          box prefab 实例数；首页→游戏→完美→Esc 回首页且最高分存档联动
#   play   <maque_player> <home.scn> <game.scn>
#          直接进入游戏主页面 autoplay 1500 帧：完美连击/特殊盒（井盖/便利店/音乐盒）+ 两次回放一致
#   input  <maque_player> <home.scn> <game.scn>
#          直接进入游戏主页面：真实指针/键盘按住 29 帧（483ms）完美起跳、
#          短按失败→结算→重开、Esc 返回首页→再次点击进入游戏
#   audio  <maque_player> <home.scn> <game.scn>
#          直接进入游戏主页面离线抓音：开始/蓄力/起跳/落地音效非静音
#
# 约定：exit 77 = 环境不满足（无渲染插件 / 无 Python），由 CTest SKIP_RETURN_CODE 识别。
set -u

MODE="${1:-}"; BIN="${2:-}"; HOME_SCN="${3:-}"; GAME_SCN="${4:-}"
if [ -z "$MODE" ] || [ -z "$BIN" ] || [ -z "$HOME_SCN" ] || [ -z "$GAME_SCN" ]; then
    echo "usage: jumps_e2e.sh <smoke|play|input|audio> <maque_player> <home.scn> <game.scn>" >&2
    exit 2
fi
SCN="$GAME_SCN"

DIR="$(cd "$(dirname "$0")" && pwd)"
# 需要 Python 生成 .sim.json / 解析 WAV（Windows 上 python3 可能是 Store 占位程序）
if [ -f "$DIR/maque_python.sh" ]; then . "$DIR/maque_python.sh"; fi
PY="${PY:-}"
if [ -z "$PY" ]; then
    for c in python3 python; do
        command -v "$c" >/dev/null 2>&1 && "$c" -c 'pass' >/dev/null 2>&1 && { PY="$c"; break; }
    done
fi

WORK="$(mktemp -d 2>/dev/null || echo "./jumps-e2e-$$")"
mkdir -p "$WORK" || exit 77
trap 'rm -rf "$WORK"' EXIT

export MAQUE_HEADLESS=1
export MAQUE_WINDOW=0x0
export MAQUE_AUDIO=off
export MAQUE_STORAGE=mem://
unset MAQUE_PRESENT MAQUE_CAPTURE MAQUE_CAPTURE_WGPU MAQUE_SIM MAQUE_SIM_CLICK 2>/dev/null || true
unset MAQUE_JUMPS_AUTOPLAY MAQUE_JUMPS_MUTE 2>/dev/null || true
unset MAQUE_AUDIO_CAPTURE 2>/dev/null || true

fail() { echo "jumps_e2e[$MODE]: FAIL $*" >&2; exit 1; }
skip() { echo "jumps_e2e[$MODE]: SKIP $*" >&2; exit 77; }

run() {  # run <log> <frames> [VAR=value ...]（当前 $SCN 为要运行的场景）
    local log="$1" frames="$2"; shift 2
    # stdout（game 日志 / runtime 状态）与 stderr（obs JSON 事件）分开写：
    # 否则块缓冲的 stdout 与行缓冲的 stderr 合并时可能把 timeout JSON 插进 game 日志行中间。
    env "$@" MAQUE_MAX_FRAMES="$frames" "$BIN" "$SCN" >"$log" 2>"$log.err"
    local rc=$?
    if [ "$rc" -ne 0 ]; then
        cat "$log" 2>/dev/null; [ -f "$log.err" ] && cat "$log.err"
        fail "运行退出码 $rc（正常结束应为 0）"
    fi
    return 0
}

check_clean() {
    local f
    for f in "$1" "$1.err"; do
        [ -f "$f" ] || continue
        if grep -qiE 'panic|Assertion failed|ERROR: AddressSanitizer|SUMMARY: AddressSanitizer|stack-overflow|runtime error:|\[script\] exception|update_failed|prefab not found|missing child|jumps: missing|jumps_home: missing' "$f"; then
            cat "$f"
            fail "运行期报错"
        fi
    done
}

need_renderer() {
    grep -q "runtime: renderer '" "$1" || { [ -f "$1.err" ] && grep -q "runtime: renderer '" "$1.err"; } || skip "渲染插件不可用（无 wgpu/GPU）"
}

trail_of() { sed -n 's/.*world_trail=\(0x[0-9a-f]*\).*/\1/p' "$1" | tail -1; }
last_land() { grep -E 'jumps: land ' "$1" | tail -1; }

case "$MODE" in
smoke)
    "$PY" - "$WORK/home_click.sim.json" "$WORK/home_key.sim.json" "$WORK/roundtrip.sim.json" <<'PY' || fail "sim 文件生成失败"
import json, sys
click, key, roundtrip = sys.argv[1], sys.argv[2], sys.argv[3]
json.dump({"name": "jumps_home_click", "space": "world", "events": [
    {"frame": 20, "type": "pointer_down", "x": 240, "y": 400, "button": 0},
    {"frame": 22, "type": "pointer_up", "x": 240, "y": 400},
]}, open(click, "w"))
json.dump({"name": "jumps_home_key", "space": "world", "events": [
    {"frame": 20, "type": "key_down", "key": 32},
    {"frame": 22, "type": "key_up", "key": 32},
]}, open(key, "w"))
# 首页点击开始 → 游戏首跳完美（483ms）→ Esc 回首页（应读回最高分 2）
json.dump({"name": "jumps_roundtrip", "space": "world", "events": [
    {"frame": 20, "type": "pointer_down", "x": 240, "y": 400, "button": 0},
    {"frame": 22, "type": "pointer_up", "x": 240, "y": 400},
    {"frame": 40, "type": "pointer_down", "x": 240, "y": 400, "button": 0},
    {"frame": 69, "type": "pointer_up", "x": 240, "y": 400},
    {"frame": 100, "type": "key_down", "key": 27},
    {"frame": 101, "type": "key_up", "key": 27},
]}, open(roundtrip, "w"))
PY

    # ① 首页真实指针点击（松开触发）→ 游戏主页面；按下不残留、不自动蓄力/起跳
    SCN="$HOME_SCN"
    run "$WORK/click.log" 90 MAQUE_SIM="$WORK/home_click.sim.json"
    check_clean "$WORK/click.log"
    need_renderer "$WORK/click.log"
    grep -q 'jumps_home: ready 480x800 best=0' "$WORK/click.log" || { cat "$WORK/click.log"; fail "首页脚本未 ready"; }
    grep -q 'jumps_home: start -> game.scn frame=22' "$WORK/click.log" || { cat "$WORK/click.log"; fail "首页点击没有切到游戏场景"; }
    grep -q 'jumps: ready 480x800' "$WORK/click.log" || { cat "$WORK/click.log"; fail "游戏主页面脚本未 ready"; }
    grep -q 'jumps: start frame=22' "$WORK/click.log" || { cat "$WORK/click.log"; fail "进入游戏后没有开始"; }
    PFX=$(grep -c "runtime: prefab 'prefabs/box.prefab.json' instantiated under entity -1" "$WORK/click.log")
    [ "$PFX" -eq 6 ] || { cat "$WORK/click.log"; fail "方块 prefab 应展开 2（首页）+ 4（游戏）= 6 个实例（实际 $PFX）"; }
    SIMLOADS=$(grep -c "runtime: sim '.*' loaded" "$WORK/click.log")
    [ "$SIMLOADS" -eq 1 ] || { cat "$WORK/click.log"; fail "切场景不应重放输入场景器（sim loaded 次数=$SIMLOADS，应为 1）"; }
    if grep -q 'jumps: jump ' "$WORK/click.log"; then
        cat "$WORK/click.log"; fail "开始游戏的那次点击不应在游戏里触发蓄力/跳跃"
    fi
    echo "  home click -> game (no leaked press) ok"

    # ② 首页真实键盘（空格松开触发）→ 游戏主页面，同样不残留按下
    SCN="$HOME_SCN"
    run "$WORK/key.log" 70 MAQUE_SIM="$WORK/home_key.sim.json"
    check_clean "$WORK/key.log"
    grep -q 'jumps_home: start -> game.scn frame=22' "$WORK/key.log" || { cat "$WORK/key.log"; fail "首页空格没有切到游戏场景"; }
    grep -q 'jumps: start frame=22' "$WORK/key.log" || { cat "$WORK/key.log"; fail "首页键盘开始后游戏没有开始"; }
    if grep -q 'jumps: jump ' "$WORK/key.log"; then
        cat "$WORK/key.log"; fail "首页键盘开始的那次按键不应在游戏里触发蓄力/跳跃"
    fi
    echo "  home keyboard -> game (no leaked press) ok"

    # ③ 首页→游戏→完美→Esc 回首页：最高分通过 storage 跨场景读回
    rm -rf "$WORK/store"
    SCN="$HOME_SCN"
    run "$WORK/roundtrip.log" 140 MAQUE_STORAGE="file://$WORK/store" MAQUE_SIM="$WORK/roundtrip.sim.json"
    check_clean "$WORK/roundtrip.log"
    grep -qE 'jumps: jump target=1 .*charge_ms=483 .*frame=69' "$WORK/roundtrip.log" || { cat "$WORK/roundtrip.log"; fail "首页进入游戏后的 483ms 蓄力没有按预期起跳"; }
    grep -qE 'jumps: land idx=1 result=perfect offset=.* gain=2 score=2 combo=1' "$WORK/roundtrip.log" || { cat "$WORK/roundtrip.log"; fail "首页进入游戏后的首跳没有完美落点"; }
    grep -q 'jumps: home frame=100' "$WORK/roundtrip.log" || { cat "$WORK/roundtrip.log"; fail "Esc 没有返回首页"; }
    grep -q 'jumps_home: ready 480x800 best=2' "$WORK/roundtrip.log" || { cat "$WORK/roundtrip.log"; fail "返回首页后没有读回最高分 2"; }
    echo "  game -> Esc -> home + best score persisted ok"

    echo "jumps_smoke: ok（首页/游戏双场景、prefab ×6、输入不残留、Esc 返回与存档联动）"
    ;;

play)
    SCN="$GAME_SCN"
    run "$WORK/a.log" 1500 MAQUE_JUMPS_AUTOPLAY=1
    run "$WORK/b.log" 1500 MAQUE_JUMPS_AUTOPLAY=1
    check_clean "$WORK/a.log"
    check_clean "$WORK/b.log"
    need_renderer "$WORK/a.log"
    grep -q 'jumps: ready 480x800 best=0 autoplay=1' "$WORK/a.log" || { cat "$WORK/a.log"; fail "游戏主页面脚本未 ready/autoplay"; }
    grep -q 'jumps: start frame=0' "$WORK/a.log" || { cat "$WORK/a.log"; fail "autoplay 没有开始"; }
    PFX=$(grep -c "runtime: prefab 'prefabs/box.prefab.json' instantiated under entity -1" "$WORK/a.log")
    [ "$PFX" -eq 4 ] || { cat "$WORK/a.log"; fail "游戏主页面方块 prefab 应展开 4 个实例（实际 $PFX）"; }
    if grep -q 'jumps: miss' "$WORK/a.log"; then cat "$WORK/a.log"; fail "autoplay 出现失误（落点判定/蓄力映射有问题）"; fi
    LANDS=$(grep -cE 'jumps: land ' "$WORK/a.log")
    [ "$LANDS" -ge 15 ] || { cat "$WORK/a.log"; fail "autoplay 跳跃次数太少（$LANDS）"; }

    # 普通连击：首次完美 +2，第二次完美 +4；特殊盒：井盖 +10 / 便利店 +15 / 音乐盒 +30
    grep -qE 'jumps: land idx=1 result=perfect .*gain=2 score=2 combo=1 special=normal' "$WORK/a.log" || { cat "$WORK/a.log"; fail "首次完美应 +2 / combo=1"; }
    grep -qE 'jumps: land idx=2 result=perfect .*gain=4 score=6 combo=2 special=normal' "$WORK/a.log" || { cat "$WORK/a.log"; fail "第二次完美应 +4 / combo=2"; }
    grep -qE 'jumps: land idx=4 result=perfect .*gain=10 .*special=manhole' "$WORK/a.log" || { cat "$WORK/a.log"; fail "井盖完美落点没有 +10"; }
    grep -qE 'jumps: land idx=8 result=perfect .*gain=15 .*special=store' "$WORK/a.log" || { cat "$WORK/a.log"; fail "便利店完美落点没有 +15"; }
    grep -qE 'jumps: land idx=12 result=perfect .*gain=30 .*special=music' "$WORK/a.log" || { cat "$WORK/a.log"; fail "音乐盒完美落点没有 +30"; }
    SCORE=$(grep -oE 'jumps: land idx=12 .*score=[0-9]+' "$WORK/a.log" | tail -1 | sed -n 's/.*score=\([0-9]*\).*/\1/p')
    [ -n "$SCORE" ] && [ "$SCORE" -ge 100 ] || { cat "$WORK/a.log"; fail "分数没有正常推进（score=$SCORE）"; }

    TA="$(trail_of "$WORK/a.log")"; TB="$(trail_of "$WORK/b.log")"
    [ -n "$TA" ] || skip "日志里没有 world_trail（引擎版本差异）"
    [ "$TA" = "$TB" ] || fail "两次回放 world_trail 不一致：$TA vs $TB"
    LA="$(last_land "$WORK/a.log")"; LB="$(last_land "$WORK/b.log")"
    [ -n "$LA" ] || { cat "$WORK/a.log"; fail "没有落点日志"; }
    [ "$LA" = "$LB" ] || fail "两次回放的落点序列不一致：'$LA' vs '$LB'"
    echo "jumps_play: ok（prefab ×4，$LANDS 跳全完美，score@idx12=$SCORE，井盖/便利店/音乐盒奖励生效，world_trail=$TA）"
    ;;

input)
    "$PY" - "$WORK/good.sim.json" "$WORK/miss.sim.json" "$WORK/key.sim.json" "$WORK/esc.sim.json" <<'PY' || fail "sim 文件生成失败"
import json, sys
good, miss, key, esc = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
json.dump({"name": "jumps_good", "space": "world", "events": [
    {"frame": 30, "type": "pointer_down", "x": 240, "y": 400, "button": 0},
    {"frame": 59, "type": "pointer_up", "x": 240, "y": 400},
]}, open(good, "w"))
json.dump({"name": "jumps_miss_restart", "space": "world", "events": [
    {"frame": 20, "type": "pointer_down", "x": 240, "y": 400, "button": 0},
    {"frame": 24, "type": "pointer_up", "x": 240, "y": 400},
    {"frame": 130, "type": "pointer_down", "x": 240, "y": 400, "button": 0},
    {"frame": 132, "type": "pointer_up", "x": 240, "y": 400},
]}, open(miss, "w"))
json.dump({"name": "jumps_key_good", "space": "world", "events": [
    {"frame": 30, "type": "key_down", "key": 32},
    {"frame": 59, "type": "key_up", "key": 32},
]}, open(key, "w"))
# 键盘首跳完美 → Esc 回首页 → 在首页再点击进入游戏
json.dump({"name": "jumps_esc_cycle", "space": "world", "events": [
    {"frame": 30, "type": "key_down", "key": 32},
    {"frame": 59, "type": "key_up", "key": 32},
    {"frame": 100, "type": "key_down", "key": 27},
    {"frame": 101, "type": "key_up", "key": 27},
    {"frame": 120, "type": "pointer_down", "x": 240, "y": 400, "button": 0},
    {"frame": 122, "type": "pointer_up", "x": 240, "y": 400},
]}, open(esc, "w"))
PY

    # ① 直接运行游戏主页面：按住 29 帧（483ms）松开 → 正好落到首块中心 → 完美
    SCN="$GAME_SCN"
    run "$WORK/good.log" 140 MAQUE_SIM="$WORK/good.sim.json"
    check_clean "$WORK/good.log"
    need_renderer "$WORK/good.log"
    grep -q 'jumps: start frame=0' "$WORK/good.log" || { cat "$WORK/good.log"; fail "游戏主页面未直接开局"; }
    grep -qE 'jumps: jump target=1 .*charge_ms=483 .*frame=59' "$WORK/good.log" || { cat "$WORK/good.log"; fail "按住/松开指针没有产生 483ms 蓄力起跳"; }
    grep -qE 'jumps: land idx=1 result=perfect offset=.* gain=2 score=2 combo=1' "$WORK/good.log" || { cat "$WORK/good.log"; fail "真实指针的首次蓄力跳没有完美落点/计分"; }
    echo "  pointer hold-release -> perfect ok"

    # ② 轻点 4 帧（~67ms 蓄力）→ 距离不够 → 坠落 → 结算 → 过 0.55s 后再点重开
    run "$WORK/miss.log" 220 MAQUE_SIM="$WORK/miss.sim.json"
    check_clean "$WORK/miss.log"
    grep -qE 'jumps: jump target=1 .*charge_ms=66' "$WORK/miss.log" || { cat "$WORK/miss.log"; fail "短按没有起跳"; }
    grep -qE 'jumps: miss idx=1 offset=-' "$WORK/miss.log" || { cat "$WORK/miss.log"; fail "跳距不足却没有判失败"; }
    grep -q 'jumps: over score=0 best=0' "$WORK/miss.log" || { cat "$WORK/miss.log"; fail "失败后没有进入结算"; }
    STARTS=$(grep -cE 'jumps: start ' "$WORK/miss.log")
    [ "$STARTS" -eq 2 ] || { cat "$WORK/miss.log"; fail "结算后点击没有重开（start 次数=$STARTS，应为 2）"; }
    grep -q 'jumps: start frame=130' "$WORK/miss.log" || { cat "$WORK/miss.log"; fail "重开没有发生在第 130 帧的点击"; }
    echo "  miss -> game over -> restart ok"

    # ③ 真实键盘：空格按住 29 帧松开 → 与指针同一套 483ms 蓄力 → 完美落点
    run "$WORK/key.log" 140 MAQUE_SIM="$WORK/key.sim.json"
    check_clean "$WORK/key.log"
    grep -qE 'jumps: land idx=1 result=perfect offset=.* gain=2 score=2' "$WORK/key.log" || { cat "$WORK/key.log"; fail "空格蓄力/松开没有产生完美落点"; }
    echo "  keyboard space hold-release -> perfect ok"

    # ④ Esc 任意时刻返回首页（不是同一场景里弹菜单），之后首页点击可再次进入游戏
    run "$WORK/esc.log" 180 MAQUE_SIM="$WORK/esc.sim.json"
    check_clean "$WORK/esc.log"
    grep -q 'jumps: home frame=100' "$WORK/esc.log" || { cat "$WORK/esc.log"; fail "Esc 没有返回首页"; }
    grep -q 'jumps_home: ready 480x800' "$WORK/esc.log" || { cat "$WORK/esc.log"; fail "Esc 后首页场景没有加载"; }
    grep -q 'jumps: start frame=122' "$WORK/esc.log" || { cat "$WORK/esc.log"; fail "回首页后再次点击没有重新进入游戏"; }
    JUMPS=$(grep -c 'jumps: jump ' "$WORK/esc.log")
    [ "$JUMPS" -eq 1 ] || { cat "$WORK/esc.log"; fail "Esc 往返后出现过期按下/多余跳跃（jump 次数=$JUMPS，应为 1）"; }
    echo "  Esc -> home scene -> click -> game ok"

    echo "jumps_input: ok（真实指针/键盘事件链：蓄力 → 起跳 → 完美/失败 → 重开 → Esc 回首页）"
    ;;

audio)
    SCN="$GAME_SCN"
    CAP="$WORK/jumps_audio.wav"
    run "$WORK/audio.log" 220 MAQUE_AUDIO=capture MAQUE_AUDIO_CAPTURE="$CAP" MAQUE_JUMPS_AUTOPLAY=1
    check_clean "$WORK/audio.log"
    need_renderer "$WORK/audio.log"
    grep -q 'jumps: ready 480x800 best=0 autoplay=1 audio=1' "$WORK/audio.log" || { cat "$WORK/audio.log"; fail "音频没有启用（audio != 1）"; }
    [ -s "$CAP" ] || { cat "$WORK/audio.log"; fail "音频抓取没有生成 WAV"; }
    "$PY" - "$CAP" <<'PY' || { cat "$WORK/audio.log"; fail "抓取的音频是静音"; }
import struct, sys, wave
w = wave.open(sys.argv[1], "rb")
nch = w.getnchannels()
data = w.readframes(w.getnframes())
assert w.getsampwidth() == 2 and len(data) > 0, (w.getsampwidth(), len(data))
vals = struct.unpack("<%dh" % (len(data) // 2), data)
rms = (sum(v * v for v in vals) / len(vals)) ** 0.5
print(f"jumps audio rms={rms:.0f} frames={len(data) // (2 * nch)}")
raise SystemExit(0 if rms > 100 else 1)
PY
    echo "jumps_audio: ok（开始/蓄力/起跳/落地音效抓取非静音）"
    ;;

*)
    echo "unknown mode '$MODE'" >&2; exit 2 ;;
esac

exit 0
