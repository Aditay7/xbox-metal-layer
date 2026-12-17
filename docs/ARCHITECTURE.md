# Xbox-to-Metal Layer Architecture Guide (`v0.3`)

This document explains how every subsystem in `xbox-metal-layer` maps Xbox Series X|S (GDK + `d3d12_xs` + RDNA2) concepts onto Apple Silicon (`arm64` + Metal + unified memory).

---

## 1. Cross-Architecture IPC: `x86_64` Wine ↔ `arm64` Metal

Windows / Xbox binaries run as `x86_64` PE32+ code under **Rosetta 2 + Wine**. Because an `x86_64` process cannot directly `dlopen` an `arm64` `Metal.framework` dylib, the layer splits into two halves:

1. **Windows PE DLL Shims (`win64-shims/` → `build/win64/*.dll`)**
   - Compiled with `zig cc -target x86_64-windows-gnu`.
   - Implements `xgameruntime.dll`, `d3d12_xs.dll` (`d3d12.dll` / `d3d12core.dll` / `dxgi.dll`), `dstorage.dll`, `GameInput.dll`, and `xaudio2_9.dll`.
2. **Native `arm64` Metal Host (`metal-backend/` → `xbox-metal-host` / `libxboxmetal.dylib`)**
   - Links directly against `Metal`, `MetalFX`, `AudioToolbox`, `Compression`, `QuartzCore`, `AppKit`, and `GameController`.
3. **Dual Transport (`include/xbox_metal_shm.h` + `include/xbox_metal_protocol.h`)**
   - **Control/Setup RPCs** use loopback TCP (`127.0.0.1:27431`).
   - **High-frequency GPU Command Lists & Buffer Uploads** use a lock-free SPSC **shared-memory ring buffer** (`CreateFileMappingA` on `Z:\tmp\xmtl_ring_<pid>.shm` ↔ `mmap` on `/tmp/xmtl_ring_<pid>.shm`), drained on `ExecuteCommandLists`.

---

## 2. Two-Stage Shader Compiler (`shader-bridge/`)

- **Stage 1 (`lift_rdna2_to_ir` in `rdna2_ir.cpp`):**
  Decodes AMD RDNA2 machine words into explicit SSA-tagged IR nodes (`IrInstr`):
  - Scalar ALU/Control: `SOP1` (`s_and_saveexec_b64`, `s_mov`, `s_not`), `SOP2`, `SOPK`, `SOPC` (`scc`), `SOPP` (branches, barriers, `s_endpgm`).
  - Vector ALU/Compare: `VOP1`, `VOP2` (`v_cndmask_b32`, float/int/bitops), `VOP3` (`v_fma_f32`, `v_mad_f32`, `v_bfe_u32`), `VOPC` (`v_cmp_*` writing `vcc_lane`).
  - Memory & Sampling: `DS` (`threadgroup` LDS read/write), `MUBUF` (`buffer_load_dword`/`buffer_store_dword`), `MIMG` (`image_sample`).
- **Stage 2 (`lower_ir_to_msl` in `rdna2_ir.cpp`):**
  Performs **EXEC-mask structurization**—turning wave-wide `EXEC` mask narrowing into per-lane `if (exec_lane)` guards and `vcc` predicates into `select(..., vcc_lane)`, then emits typed **Metal Shading Language (MSL)**.
- **DXBC / DXIL (`shader_bridge.cpp`):**
  Parses `DXBC` chunks (`DXIL`, `SHEX`, `RTS0`) and probes `libmetalirconverter.dylib` (Apple Metal Shader Converter) for DXIL lowering.

---

## 3. GPU Resource, Descriptor & Modern Pipeline Mapping (`metal-backend/`)

- **Unified Memory + LRU Eviction (`MetalBackend::ensure_vram_budget`):**
  Enforces `XMTL_VRAM_BUDGET_MB` across `MTLBuffer` and `MTLTexture` allocations, evicting least-recently-used `XMTL_RES_FLAG_EVICTABLE` resources under memory pressure.
- **Bindless Descriptor Tables (`OP_BIND_DESC_TABLE` / `GPU_CMD_SET_DESC_TABLE`):**
  Packs `CBV`/`SRV`/`UAV` GPU addresses (`[MTLBuffer gpuAddress]` / `[MTLTexture gpuResourceID]`) into a Metal Argument Buffer and calls `useResource:` on the render encoder.
- **3D Rendering, Mesh Shaders & Ray Tracing:**
  - Depth targets (`D32_FLOAT` + `MTLDepthStencilState`), 16/32-bit index buffers (`DrawIndexedInstanced`), 2D textures & samplers, viewports/scissors.
  - Mesh Shader pipelines via `MTLMeshRenderPipelineDescriptor` + `drawMeshThreadgroups` (`macOS 15+`).
  - Hardware Ray Tracing via `MTLPrimitiveAccelerationStructureDescriptor` (BLAS), `MTLInstanceAccelerationStructureDescriptor` (TLAS), and `metal::raytracing::intersector`.

---

## 4. Console Memory, Streaming & Audio (`win64-shims/`)

- **Xbox Physical Page Aliasing (`xgameruntime.c`):** `XMemCreatePhysicalPages` / `XMemMapPhysicalPages` back multiple virtual addresses to a single physical memory section.
- **Async `XTaskQueue`:** Dedicated Win32 worker thread + semaphore queue.
- **Compressed DirectStorage (`dstorage_read`):** Supports uncompressed `MTLIOCommandQueue` streaming as well as `ZLIB`, `LZ4`, and `LZFSE` decompression via Apple's `libcompression`.
- **Audio (`xaudio2_9.c`):** Decodes both PCM and **IMA-ADPCM** (`0x0011`) voice buffers and streams to macOS `AudioToolbox` (`AudioQueue`).
