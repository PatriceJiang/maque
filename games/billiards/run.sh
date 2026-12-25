#!/usr/bin/env bash
# 启动 MAQUE 8-BALL（从仓库根运行，保证默认中文字体正确解析）。
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
cd "$ROOT"

BIN=""
for b in build-3d build; do
    exe="$b/samples/player/maque_player"
    cache="$b/CMakeCache.txt"
    if [ -x "$exe" ] && [ -f "$cache" ] && grep -q '^MAQUE_PHYSICS3D_BACKEND:STRING=rapier' "$cache"; then
        BIN="$exe"
        break
    fi
done

if [ -z "$BIN" ]; then
    cat >&2 <<'MSG'
未找到启用 Rapier3D 的 maque_player 构建。
先构建（需要 cargo / Rust 工具链）：

  cmake -S . -B build-3d -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DMAQUE_PHYSICS3D_BACKEND=rapier
  cmake --build build-3d --target maque_player maque_gfx --parallel

再运行： games/billiards/run.sh
MSG
    exit 1
fi

exec "$BIN" games/billiards/menu.scn
