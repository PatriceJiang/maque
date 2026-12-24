#!/usr/bin/env bash
# Launcher for samples/jumps with sound enabled.
# Engine default audio backend is null (CI/headless); jump-jump needs SDL audio for charge/sfx.
set -eu
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PLAYER="${MAQUE_PLAYER:-}"
if [ -z "$PLAYER" ]; then
    for cand in "$ROOT/build/samples/player/maque_player" \
                "$ROOT/build-win/samples/player/maque_player.exe" \
                "$ROOT/build-dbg/samples/player/maque_player" \
                "$ROOT/build-headless-native/samples/player/maque_player"; do
        if [ -x "$cand" ]; then PLAYER="$cand"; break; fi
    done
fi
if [ -z "$PLAYER" ] || [ ! -x "$PLAYER" ]; then
    echo "jumps: maque_player not found; build first or set MAQUE_PLAYER" >&2
    exit 1
fi
export MAQUE_AUDIO="${MAQUE_AUDIO:-sdl}"
exec "$PLAYER" "$ROOT/samples/jumps/home.scn" "$@"
