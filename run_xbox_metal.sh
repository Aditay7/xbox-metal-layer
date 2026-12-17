#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
HOST_BIN="$ROOT/build/xbox-metal-host"
SHIM_DIR="$ROOT/build/win64"

if [[ $# -lt 1 ]]; then
    echo "Usage: $0 <path-to-game.exe> [args...]"
    echo "Env options:"
    echo "  XMTL_HEADLESS=1        Use offscreen Metal target instead of NSWindow"
    echo "  XMTL_PREFIX=<dir>      Wine prefix path (default: \$HOME/.xbox-metal-prefix)"
    echo "  XMTL_BOTTLE=<name>     Use CrossOver bottle instead of WineForge prefix"
    echo "  XMTL_HOST_PORT=<port>  Loopback RPC port (default: 27431)"
    exit 1
fi

GAME_EXE="$1"
shift

PORT="${XMTL_HOST_PORT:-27431}"
HOST_FLAGS=(--port "$PORT")
if [[ "${XMTL_HEADLESS:-0}" == "1" ]]; then
    HOST_FLAGS+=(--headless)
fi

"$HOST_BIN" "${HOST_FLAGS[@]}" &
HOST_PID=$!
cleanup() {
    kill "$HOST_PID" 2>/dev/null || true
    wait "$HOST_PID" 2>/dev/null || true
}
trap cleanup EXIT

sleep 0.4

GAME_DIR="$(cd "$(dirname "$GAME_EXE")" && pwd)"
GAME_BASE="$(basename "$GAME_EXE")"

export XMTL_HOST_PORT="$PORT"
export WINEDLLOVERRIDES="xgameruntime,d3d12_xs,d3d12,d3d12core,dxgi,dstorage,GameInput,xaudio2_9,xaudio2_9redist=n,b;mscoree,mshtml="
export WINEPATH="Z:${SHIM_DIR};${WINEPATH:-}"

WINEFORGE_BIN="/Applications/WineForge.app/Contents/Resources/Engine/WineForgeCore/bin/wine"
CROSSOVER_BIN="/Applications/CrossOver.app/Contents/SharedSupport/CrossOver/bin/wine"

if [[ -n "${XMTL_BOTTLE:-}" && -x "$CROSSOVER_BIN" ]]; then
    cd "$GAME_DIR"
    "$CROSSOVER_BIN" --bottle "$XMTL_BOTTLE" "$GAME_BASE" "$@"
elif [[ -x "$WINEFORGE_BIN" ]]; then
    export WINEPREFIX="${XMTL_PREFIX:-$HOME/.xbox-metal-prefix}"
    export WINEESYNC=1
    mkdir -p "$WINEPREFIX"
    cd "$GAME_DIR"
    "$WINEFORGE_BIN" "$GAME_BASE" "$@"
elif [[ -x "$CROSSOVER_BIN" ]]; then
    BOTTLE="${XMTL_BOTTLE:-XboxMetal}"
    CXBOTTLE_BIN="/Applications/CrossOver.app/Contents/SharedSupport/CrossOver/bin/cxbottle"
    if [[ ! -d "$HOME/Library/Application Support/CrossOver/Bottles/$BOTTLE" ]]; then
        "$CXBOTTLE_BIN" --bottle "$BOTTLE" --create --template win11_64
    fi
    cd "$GAME_DIR"
    "$CROSSOVER_BIN" --bottle "$BOTTLE" "$GAME_BASE" "$@"
else
    echo "Error: Neither WineForge.app nor CrossOver.app found in /Applications" >&2
    exit 1
fi
