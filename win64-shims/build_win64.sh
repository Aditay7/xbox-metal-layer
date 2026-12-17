#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$ROOT/build/win64"
mkdir -p "$OUT"

CC="zig cc -target x86_64-windows-gnu -O2 -Wall -Wextra -I$ROOT/include -I$ROOT/win64-shims"

echo "[win64] Compiling xgameruntime.dll..."
$CC -shared "$ROOT/win64-shims/xgameruntime.c" -o "$OUT/xgameruntime.dll"

echo "[win64] Compiling d3d12_xs.dll (plus d3d12.dll, d3d12core.dll, dxgi.dll)..."
$CC -shared "$ROOT/win64-shims/d3d12_xs.c" "$ROOT/win64-shims/xmtl_win_client.c" -lws2_32 -o "$OUT/d3d12_xs.dll"
cp "$OUT/d3d12_xs.dll" "$OUT/d3d12.dll"
cp "$OUT/d3d12_xs.dll" "$OUT/d3d12core.dll"
cp "$OUT/d3d12_xs.dll" "$OUT/dxgi.dll"

echo "[win64] Compiling dstorage.dll..."
$CC -shared "$ROOT/win64-shims/dstorage.c" "$ROOT/win64-shims/xmtl_win_client.c" -lws2_32 -o "$OUT/dstorage.dll"

echo "[win64] Compiling GameInput.dll..."
$CC -shared "$ROOT/win64-shims/gameinput.c" "$ROOT/win64-shims/xmtl_win_client.c" -lws2_32 -o "$OUT/GameInput.dll"

echo "[win64] Compiling xaudio2_9.dll & xaudio2_9redist.dll..."
$CC -shared "$ROOT/win64-shims/xaudio2_9.c" "$ROOT/win64-shims/xmtl_win_client.c" -lws2_32 -o "$OUT/xaudio2_9.dll"
cp "$OUT/xaudio2_9.dll" "$OUT/xaudio2_9redist.dll"

echo "[win64] Compiling win64_gdk_triangle.exe..."
$CC "$ROOT/tests/win64_gdk_triangle.c" "$OUT/xgameruntime.dll" "$OUT/d3d12_xs.dll" -o "$OUT/win64_gdk_triangle.exe"

echo "[win64] Built artifacts in $OUT:"
ls -lh "$OUT"
