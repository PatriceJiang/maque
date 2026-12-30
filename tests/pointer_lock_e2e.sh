#!/usr/bin/env bash
# 鼠标锁定 / 相对鼠标位移端到端（docs/19）：
#   ① 真实事件链路（MAQUE_SIM_POINTER_AT rel/down/up + MAQUE_SIM_KEY_AT F4）验证：
#      on_start 锁定 → 帧内多事件相对位移累计 & 单事件回调值 → 锁定阻断 UI 命中 →
#      空闲帧归零 → F4 面板暂停/恢复锁定 → 解锁恢复 UI 命中；
#   ② 控制面（MAQUE_CONTROL=1）验证：Input.pointer_lock_status / Input.set_pointer_lock /
#      Input.inject(dx,dy) 与只读/状态一致性。
set -u
. "$(dirname "$0")/maque_python.sh"
[ -f "${MAQUE_REPO_ROOT:-}/tests/maque_python.sh" ] && . "$MAQUE_REPO_ROOT/tests/maque_python.sh"

PLAYER="$1"
SCENE="$2"
WORK="$3"

rm -rf "$WORK"
mkdir -p "$WORK"
export MAQUE_HEADLESS=1

fail() { echo "pointer_lock_e2e: FAIL $*" >&2; exit 1; }

# ---- ① 脚本 API + 设备事件链路 + F4 面板暂停/恢复 ----
MAQUE_SIM_POINTER_AT="2:rel:10:-4;2:rel:15:-6;2:down:160:120:0;2:up:160:120:0;8:down:160:120:0;8:up:160:120:0" \
MAQUE_SIM_KEY_AT="4:1004,6:1004" \
timeout 120 "$PLAYER" --frames 10 "$SCENE" > "$WORK/run1.log" 2>&1
RC=$?
[ "$RC" -eq 0 ] || { cat "$WORK/run1.log"; fail "run1 player exit=$RC"; }
grep -q "\[game\] pointer_lock: PASS" "$WORK/run1.log" || { cat "$WORK/run1.log"; fail "run1 脚本自检未通过"; }

# ---- ② 控制面 Input.pointer_lock_status / Input.set_pointer_lock / Input.inject(dx,dy) ----
cat <<'EOF' > "$WORK/ctl.in"
{"jsonrpc":"2.0","id":1,"method":"Input.pointer_lock_status","params":{}}
{"jsonrpc":"2.0","id":2,"method":"Input.set_pointer_lock","params":{"locked":false}}
{"jsonrpc":"2.0","id":3,"method":"Input.pointer_lock_status","params":{}}
{"jsonrpc":"2.0","id":4,"method":"Input.set_pointer_lock","params":{"locked":true}}
{"jsonrpc":"2.0","id":5,"method":"Input.inject","params":{"type":2,"x":160,"y":120,"dx":12.5,"dy":-5.25}}
{"jsonrpc":"2.0","id":6,"method":"Runtime.step","params":{"frames":1}}
{"jsonrpc":"2.0","id":7,"method":"Runtime.step","params":{"frames":1}}
EOF

MAQUE_CONTROL=- MAQUE_GAME_CTL_MODE=1 \
timeout 120 "$PLAYER" "$SCENE" < "$WORK/ctl.in" > "$WORK/run2.log" 2>&1
RC=$?
[ "$RC" -eq 0 ] || { cat "$WORK/run2.log"; fail "run2 control player exit=$RC"; }

"$PY" - "$WORK/run2.log" <<'PYEOF' || fail "run2 控制面断言失败"
import json, sys
text = open(sys.argv[1], encoding="utf-8", errors="replace").read()
res = {}
for line in text.splitlines():
    s = line.strip()
    if s.startswith("{") and '"jsonrpc"' in s:
        try:
            obj = json.loads(s)
            if "id" in obj:
                res[obj["id"]] = obj.get("result")
        except Exception:
            pass
assert res.get(1) == {"locked": True, "requested": True}, f"id1={res.get(1)}"
assert res.get(2) == {"ok": True, "locked": False, "requested": False}, f"id2={res.get(2)}"
assert res.get(3) == {"locked": False, "requested": False}, f"id3={res.get(3)}"
assert res.get(4) == {"ok": True, "locked": True, "requested": True}, f"id4={res.get(4)}"
assert "[game] ctl_state f=0 locked=1 dx=12.50 dy=-5.25" in text, f"missing injected delta in:\n{text}"
assert "[game] ctl_state f=1 locked=1 dx=0.00 dy=0.00" in text, f"delta did not reset in:\n{text}"
PYEOF

echo "pointer_lock_e2e: PASS（锁定开关/相对位移/UI 隔离/F4 暂停恢复/控制面全部通过）"
