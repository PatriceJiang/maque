#!/usr/bin/env bash
# 启动《回声盲道》（从仓库根运行，保证默认中文字体正确解析）。
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
cd "$ROOT"

BIN=""
for b in build-3d build; do
    exe="$b/samples/player/maque_player"
    if [ -x "$exe" ]; then BIN="$exe"; break; fi
done
if [ -z "$BIN" ]; then
    cat >&2 <<'MSG'
未找到 maque_player，请先构建：
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build build --target maque_player maque_gfx --parallel
再运行： games/echo-maze/run.sh
MSG
    exit 1
fi
# 引擎音频默认是 null（静音逻辑播放）；这是一款靠听回声玩的游戏，启动时默认打开真实设备。
# 需要保持静音调试时可显式传 MAQUE_AUDIO=null。
export MAQUE_AUDIO="${MAQUE_AUDIO:-auto}"
exec "$BIN" games/echo-maze/menu.scn
