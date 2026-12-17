# Xbox-to-Metal Translation Layer (`xbox-metal-layer`)

Modular Xbox Series GDK & DirectX 12 (`d3d12_xs`) → Apple Silicon **Metal** translation layer.

## Architecture

- **`include/xbox_metal_protocol.h`** — Shared binary RPC & GPU command-stream protocol between `x86_64` Wine/Rosetta 2 shims and the native `arm64` Metal host.
- **`metal-backend/`** (`libxboxmetal.dylib`, `xbox-metal-host`) — Native `arm64` Objective-C++/C++20 backend:
  - `MTLDevice` / `MTLCommandQueue` / `CAMetalLayer` + `NSWindow` (or `--headless`)
  - Unified-memory VRAM budget enforcement (`MTLBuffer` / `MTLTexture`)
  - `MTLSharedEvent` timeline fences
  - `MTLIOCommandQueue` DirectStorage file-to-GPU streaming
  - `GCController` (`GameController.framework`) polling
- **`shader-bridge/`** (`libshader_bridge.a`) — DXBC container parser and AMD **RDNA2 ISA → Metal Shading Language (MSL)** translator.
- **`win64-shims/`** (`x86_64-windows-gnu` PE DLLs via `zig cc`):
  - `xgameruntime.dll`, `d3d12_xs.dll`, `d3d12.dll`, `d3d12core.dll`, `dxgi.dll`, `dstorage.dll`, `GameInput.dll`
- **`tools/pe_inspector.py`** — Zero-dependency PE32+ & Xbox GDK binary analyzer.

## Build & Test

```zsh
# Native arm64 Metal backend & CTest suite
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure

# Windows x86_64 PE DLL shims + test executable
./win64-shims/build_win64.sh

# Inspect any .exe
python3 tools/pe_inspector.py build/win64/win64_gdk_triangle.exe

# Run end-to-end (x86_64 Wine/CrossOver -> native arm64 Metal host)
XMTL_HEADLESS=1 ./run_xbox_metal.sh build/win64/win64_gdk_triangle.exe
```

## Current Scope & Limits

- **Verified working:** Native Apple M4 Metal compute/render/fence/DirectStorage pipeline, RDNA2 compute shader translation, PE32+ inspection, and end-to-end `x86_64` Windows GDK + D3D12_XS execution over Wine/CrossOver into native `arm64` Metal.
- **Not yet complete for full commercial Xbox Series AAA games:** Full RDNA2 graphics ISA coverage, Apple `metal-shaderconverter` DXIL lowering integration, descriptor-heap argument-buffer binding for complex multi-pass scenes, and `16 GB` unified-memory limits for titles requiring `>16 GB` RAM+VRAM.
