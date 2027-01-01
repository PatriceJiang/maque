#!/usr/bin/env bash
# Build maque_web and optionally serve it (Unix counterpart of tools/web/build.ps1).
set -euo pipefail

BuildDir="build-wasm"
Config="Release"
Game=""
Serve=0
Port=8080
Open=0

usage() {
    cat <<EOF
Usage: $(basename "$0") [options]

  -b, --build-dir DIR   Build directory relative to repo root (default: build-wasm)
  -c, --config NAME     CMake build type (default: Release)
  -g, --game DIR        Game directory to serve (requires --serve)
      --serve           Start the local web server after building
  -p, --port PORT       Server port (default: 8080)
      --open            Open the URL in a browser (requires --serve)
  -h, --help            Show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        -b|--build-dir)
            [[ $# -ge 2 ]] || { echo "error: $1 requires a value" >&2; exit 2; }
            BuildDir="$2"; shift 2 ;;
        --build-dir=*)
            BuildDir="${1#*=}"; shift ;;
        -c|--config)
            [[ $# -ge 2 ]] || { echo "error: $1 requires a value" >&2; exit 2; }
            Config="$2"; shift 2 ;;
        --config=*)
            Config="${1#*=}"; shift ;;
        -g|--game)
            [[ $# -ge 2 ]] || { echo "error: $1 requires a value" >&2; exit 2; }
            Game="$2"; shift 2 ;;
        --game=*)
            Game="${1#*=}"; shift ;;
        --serve)
            Serve=1; shift ;;
        -p|--port)
            [[ $# -ge 2 ]] || { echo "error: $1 requires a value" >&2; exit 2; }
            Port="$2"; shift 2 ;;
        --port=*)
            Port="${1#*=}"; shift ;;
        --open)
            Open=1; shift ;;
        -h|--help)
            usage; exit 0 ;;
        *)
            echo "error: unknown argument: $1" >&2
            usage >&2
            exit 2 ;;
    esac
done

ScriptDir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
RepoRoot="$(cd "$ScriptDir/../.." && pwd)"

# Locate Emscripten SDK: $EMSDK -> .deps/emsdk -> PATH
Emsdk="${EMSDK:-}"
if [[ -z "$Emsdk" || ! -f "$Emsdk/upstream/emscripten/emcc" ]]; then
    LocalEmsdk="$RepoRoot/.deps/emsdk"
    if [[ -f "$LocalEmsdk/upstream/emscripten/emcc" ]]; then
        Emsdk="$LocalEmsdk"
    fi
fi
if [[ -n "$Emsdk" ]]; then
    export EMSDK="$Emsdk"
    # emsdk writes its toolchain config here on activate; emcc relies on it.
    if [[ -z "${EM_CONFIG:-}" && -f "$Emsdk/.emscripten" ]]; then
        export EM_CONFIG="$Emsdk/.emscripten"
    fi
    EmDir="$Emsdk/upstream/emscripten"
    ExtraPaths=("$Emsdk" "$EmDir")
    for NodeDir in "$Emsdk"/node/*/; do
        if [[ -d "$NodeDir" ]]; then
            ExtraPaths+=("${NodeDir%/}/bin")
            break
        fi
    done
    for p in "${ExtraPaths[@]}"; do
        PATH="$p:$PATH"
    done
    export PATH
fi

if ! command -v emcmake >/dev/null 2>&1; then
    echo "error: emcmake not found. Set EMSDK or install the emsdk to .deps/emsdk." >&2
    exit 1
fi

if [[ "$BuildDir" = /* ]]; then
    BuildPath="$BuildDir"
else
    BuildPath="$RepoRoot/$BuildDir"
fi
mkdir -p "$BuildPath"
TmpDir="$BuildPath/.tmp"
mkdir -p "$TmpDir"
# PowerShell sets TEMP/TMP; the Unix equivalent is TMPDIR.
export TMPDIR="$TmpDir"

echo "[maque-web] Configuring $BuildDir ($Config)..."
emcmake cmake -S "$RepoRoot" -B "$BuildPath" -G Ninja "-DCMAKE_BUILD_TYPE=$Config" -DMAQUE_WASM=ON

echo "[maque-web] Building maque_web..."
cmake --build "$BuildPath" --target maque_web --parallel

if [[ "$Serve" -eq 1 ]]; then
    ServeArgs=(
        "$RepoRoot/tools/web/serve.mjs"
        "--dir" "$BuildPath/samples/web"
        "--port" "$Port"
    )
    OpenUrl="http://127.0.0.1:$Port/"
    if [[ -n "$Game" ]]; then
        if [[ "$Game" = /* ]]; then
            GamePath="$Game"
        else
            GamePath="$RepoRoot/$Game"
        fi
        ServeArgs+=("--game" "$GamePath")
        if [[ -f "$GamePath/menu.scn" ]]; then
            OpenUrl="http://127.0.0.1:$Port/menu.scn"
        fi
    fi
    if [[ "$Open" -eq 1 ]]; then
        if command -v xdg-open >/dev/null 2>&1; then
            xdg-open "$OpenUrl" >/dev/null 2>&1 &
        elif command -v open >/dev/null 2>&1; then
            open "$OpenUrl" >/dev/null 2>&1 &
        else
            echo "[maque-web] Cannot open browser; visit $OpenUrl" >&2
        fi
    fi
    exec node "${ServeArgs[@]}"
fi
