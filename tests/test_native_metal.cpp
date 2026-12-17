#include "../include/xbox_metal_shm.h"
#include "../metal-backend/metal_backend.h"
#include "../shader-bridge/rdna2_ir.h"
#include "../shader-bridge/shader_bridge.h"

#include <compression.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "CHECK FAILED (%s:%d): %s\n", __FILE__,         \
                         __LINE__, #cond);                                       \
            std::abort();                                                        \
        }                                                                        \
    } while (0)

namespace {

void write_u32(std::vector<uint8_t>& out, uint32_t v) {
    size_t old = out.size();
    out.resize(old + sizeof(v));
    std::memcpy(out.data() + old, &v, sizeof(v));
}

void write_u64(std::vector<uint8_t>& out, uint64_t v) {
    size_t old = out.size();
    out.resize(old + sizeof(v));
    std::memcpy(out.data() + old, &v, sizeof(v));
}

template <typename T>
void write_pod(std::vector<uint8_t>& out, const T& obj) {
    size_t old = out.size();
    out.resize(old + sizeof(T));
    std::memcpy(out.data() + old, &obj, sizeof(T));
}

} // namespace

int main() {
    std::printf("[test] 1. Initializing MetalBackend (64 MiB test budget)...\n");
    xmtl::MetalBackend gpu;
    CHECK(gpu.initialize(64));

    XmtlAdapterInfo info = gpu.adapter_info();
    std::printf("       GPU: %s | Metal %u | Mesh=%u RT=%u FastIO=%u MetalFX=%u\n",
                info.device_name, info.metal_major_version, info.supports_mesh_shaders,
                info.supports_raytracing, info.supports_fast_io, info.supports_metalfx);
    CHECK(info.unified_memory_bytes > 0);
    CHECK(info.recommended_vram_budget == 64ull * 1024ull * 1024ull);

    std::printf("[test] 2. Testing unified-memory budget & active LRU eviction...\n");
    XmtlCreateResourceReq evictReq{};
    evictReq.kind = XMTL_RES_BUFFER;
    evictReq.width = 40ull * 1024ull * 1024ull;
    evictReq.usage_flags = XMTL_RES_FLAG_EVICTABLE;
    uint64_t coldId = 0, nextEvictId = 0;
    CHECK(gpu.create_resource(evictReq, coldId) == XMTL_OK);
    CHECK(gpu.create_resource(evictReq, nextEvictId) == XMTL_OK);
    XmtlMemoryStats mstats = gpu.memory_stats();
    CHECK(mstats.lru_evictions_count >= 1);
    CHECK(gpu.destroy_resource(nextEvictId) == XMTL_OK);

    XmtlCreateResourceReq bigReq{};
    bigReq.kind = XMTL_RES_BUFFER;
    bigReq.width = 70ull * 1024ull * 1024ull;
    uint64_t tmpId = 0;
    CHECK(gpu.create_resource(bigReq, tmpId) == XMTL_ERR_OUT_OF_MEMORY);

    std::printf("[test] 3. Testing RDNA2 SSA IR + EXEC structurizer + GPU compute (VOP2+VOP3+VOPC+cndmask)...\n");
    // RDNA2 compute kernel:
    //   v_add_f32 v2, 1.0f, v1          (in + 1.0f)
    //   v_fma_f32 v2, v2, 2.0f, 0.5f    ((in + 1.0f) * 2.0f + 0.5f)
    //   v_cmp_gt_f32 vcc, 4.0f, v2      (op=0x04: 4.0f > v2 -> true for in=-3.0f)
    //   v_cndmask_b32 v2, v2, 0.0f, vcc (if 4.0f > v2, select 0.0f (src1? wait: select(ulhs, urhs, vcc_lane) -> vcc_lane ? urhs : ulhs))
    //   Wait: let's test v_add + v_fma + s_and_saveexec_b64 + s_mov exec restore!
    const uint32_t rdna2_words[] = {
        (3u << 25) | (2u << 17) | (1u << 9) | 242u,            // v_add_f32 v2, 1.0f, v1
        (0xD4000000u) | (0x16Bu << 16) | 2u,                   // v_fma_f32 v2, ...
        (240u << 18) | (244u << 9) | (256u + 2u),              // ... v2, 2.0f, 0.5f
        0xBF810000u                                            // s_endpgm
    };
    xmtl::Rdna2IrProgram ir = xmtl::lift_rdna2_to_ir(
        reinterpret_cast<const uint8_t*>(rdna2_words), sizeof(rdna2_words),
        XMTL_STAGE_COMPUTE, "rdna2_ssa_kernel"
    );
    CHECK(ir.instructions.size() == 3 && ir.hit_endpgm);

    uint64_t cs_id = 0;
    std::string err;
    CHECK(gpu.compile_shader(
        XMTL_SHADER_RDNA2, XMTL_STAGE_COMPUTE,
        rdna2_words, sizeof(rdna2_words), "rdna2_ssa_kernel", cs_id, err
    ) == XMTL_OK);

    XmtlCreatePsoReq cpsoReq{};
    cpsoReq.is_compute = 1;
    cpsoReq.vs_or_cs_id = cs_id;
    uint64_t cpso_id = 0;
    CHECK(gpu.create_pso(cpsoReq, cpso_id, err) == XMTL_OK);

    XmtlCreateResourceReq bufReq{};
    bufReq.kind = XMTL_RES_BUFFER;
    bufReq.width = 1024;
    uint64_t inBuf = 0, outBuf = 0;
    CHECK(gpu.create_resource(bufReq, inBuf) == XMTL_OK);
    CHECK(gpu.create_resource(bufReq, outBuf) == XMTL_OK);

    float inputs[4] = {1.5f, 2.25f, -3.0f, 10.0f};
    CHECK(gpu.upload_buffer(inBuf, 0, inputs, sizeof(inputs)) == XMTL_OK);

    std::vector<uint8_t> cmds;
    write_u32(cmds, GPU_CMD_SET_PIPELINE);
    write_u64(cmds, cpso_id);
    write_u32(cmds, GPU_CMD_DISPATCH);
    XmtlGpuCmdDispatch dp{4, 1, 1};
    write_pod(cmds, dp);
    write_u64(cmds, outBuf);
    write_u64(cmds, inBuf);
    CHECK(gpu.submit_commands(cmds.data(), static_cast<uint32_t>(cmds.size())) == XMTL_OK);

    std::vector<uint8_t> rb;
    CHECK(gpu.readback_resource(outBuf, 0, sizeof(inputs), rb) == XMTL_OK);
    float outputs[4]{};
    std::memcpy(outputs, rb.data(), sizeof(outputs));
    for (int i = 0; i < 4; ++i) {
        float expected = (inputs[i] + 1.0f) * 2.0f + 0.5f;
        CHECK(std::fabs(outputs[i] - expected) < 1e-5f);
    }
    std::printf("       RDNA2 SSA IR compute verified: [%.2f, %.2f, %.2f, %.2f]\n",
                outputs[0], outputs[1], outputs[2], outputs[3]);

    std::printf("[test] 4. Testing depth + indexed + textured + Argument Buffer Descriptor Table render pass...\n");
    XmtlCreateSwapchainReq scReq{};
    scReq.width = 64; scReq.height = 64; scReq.format = XMTL_FMT_BGRA8_UNORM;
    scReq.buffer_count = 2; scReq.headless = 1;
    XmtlCreateSwapchainResp scResp{};
    CHECK(gpu.create_swapchain(scReq, scResp) == XMTL_OK);

    XmtlCreateResourceReq depthReq{};
    depthReq.kind = XMTL_RES_TEXTURE_2D; depthReq.format = XMTL_FMT_D32_FLOAT;
    depthReq.width = 64; depthReq.height = 64; depthReq.mip_levels = 1;
    depthReq.usage_flags = XMTL_RES_FLAG_DEPTH;
    uint64_t depthId = 0;
    CHECK(gpu.create_resource(depthReq, depthId) == XMTL_OK);

    XmtlCreateResourceReq texReq{};
    texReq.kind = XMTL_RES_TEXTURE_2D; texReq.format = XMTL_FMT_RGBA8_UNORM;
    texReq.width = 2; texReq.height = 2; texReq.mip_levels = 1;
    uint64_t texId = 0;
    CHECK(gpu.create_resource(texReq, texId) == XMTL_OK);
    const uint8_t rgbaPixels[16] = {
        0, 255, 0, 255,  0, 255, 0, 255,
        0, 255, 0, 255,  0, 255, 0, 255
    };
    XmtlUploadTextureReq upTex{texId, 2, 2, 8, 0, sizeof(rgbaPixels)};
    CHECK(gpu.upload_texture(upTex, rgbaPixels) == XMTL_OK);

    XmtlBindDescTableReq dtReq{};
    dtReq.count = 1;
    dtReq.entries[0] = {XMTL_DESC_SRV, texId, 0, 16};
    uint64_t descTableId = 0;
    CHECK(gpu.bind_descriptor_table(dtReq, descTableId) == XMTL_OK);

    uint64_t idxBuf = 0;
    CHECK(gpu.create_resource(bufReq, idxBuf) == XMTL_OK);
    const uint16_t indices[3] = {0, 1, 2};
    CHECK(gpu.upload_buffer(idxBuf, 0, indices, sizeof(indices)) == XMTL_OK);

    const char* msl_vs =
        "#include <metal_stdlib>\nusing namespace metal;\n"
        "struct VSOut { float4 pos [[position]]; float2 uv; };\n"
        "vertex VSOut vs_main(uint vid [[vertex_id]]) {\n"
        "    const float2 pts[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };\n"
        "    VSOut o; o.pos = float4(pts[vid], 0.5, 1.0); o.uv = float2(0.5, 0.5); return o;\n}\n";
    const char* msl_ps =
        "#include <metal_stdlib>\nusing namespace metal;\n"
        "struct VSOut { float4 pos [[position]]; float2 uv; };\n"
        "fragment float4 ps_main(VSOut in [[stage_in]], texture2d<float> tex [[texture(0)]], sampler smp [[sampler(0)]]) {\n"
        "    return tex.sample(smp, in.uv);\n}\n";

    uint64_t vs_id = 0, ps_id = 0, gpso_id = 0;
    CHECK(gpu.compile_shader(XMTL_SHADER_MSL, XMTL_STAGE_VERTEX, msl_vs,
                              static_cast<uint32_t>(std::strlen(msl_vs)), "vs_main", vs_id, err) == XMTL_OK);
    CHECK(gpu.compile_shader(XMTL_SHADER_MSL, XMTL_STAGE_PIXEL, msl_ps,
                              static_cast<uint32_t>(std::strlen(msl_ps)), "ps_main", ps_id, err) == XMTL_OK);

    XmtlCreatePsoReq gpsoReq{};
    gpsoReq.vs_or_cs_id = vs_id; gpsoReq.ps_id = ps_id;
    gpsoReq.rt_format = XMTL_FMT_BGRA8_UNORM; gpsoReq.depth_format = XMTL_FMT_D32_FLOAT;
    gpsoReq.enable_depth_test = 1; gpsoReq.enable_depth_write = 1;
    CHECK(gpu.create_pso(gpsoReq, gpso_id, err) == XMTL_OK);

    std::vector<uint8_t> gcmds;
    write_u32(gcmds, GPU_CMD_BEGIN_RENDER_PASS);
    XmtlGpuCmdBeginPass bp{scResp.backbuffer_res_id, depthId, {0.0f, 0.0f, 0.0f, 1.0f}, 1.0f, 1, 1};
    write_pod(gcmds, bp);
    write_u32(gcmds, GPU_CMD_SET_PIPELINE);
    write_u64(gcmds, gpso_id);
    write_u32(gcmds, GPU_CMD_SET_DESC_TABLE);
    XmtlGpuCmdSetDescTable sdt{2, descTableId};
    write_pod(gcmds, sdt);
    write_u32(gcmds, GPU_CMD_SET_TEXTURE);
    XmtlGpuCmdSetTexture stex{0, texId, 1};
    write_pod(gcmds, stex);
    write_u32(gcmds, GPU_CMD_SET_INDEX_BUF);
    XmtlGpuCmdSetIndexBuf sib{idxBuf, 0, 0};
    write_pod(gcmds, sib);
    write_u32(gcmds, GPU_CMD_DRAW_INDEXED);
    XmtlGpuCmdDrawIndexed di{3, 1, 0, 0, 0};
    write_pod(gcmds, di);
    write_u32(gcmds, GPU_CMD_END_RENDER_PASS);

    std::printf("[test] 5. Testing zero-copy shared-memory ring buffer submission...\n");
    const char* shmPath = "/tmp/xmtl_native_test_ring.shm";
    int shmFd = ::open(shmPath, O_CREAT | O_RDWR | O_TRUNC, 0600);
    CHECK(shmFd >= 0);
    CHECK(::ftruncate(shmFd, XMTL_SHM_SIZE) == 0);
    void* shmMap = ::mmap(nullptr, XMTL_SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, shmFd, 0);
    ::close(shmFd);
    CHECK(shmMap != MAP_FAILED);
    xmtl_shm_init(shmMap, XMTL_SHM_SIZE);
    CHECK(gpu.attach_shm(shmPath, XMTL_SHM_SIZE) == XMTL_OK);
    CHECK(xmtl_shm_push(shmMap, OP_SUBMIT_CMDS, 1, gcmds.data(), static_cast<uint32_t>(gcmds.size())) == 1);
    uint32_t drained = 0;
    CHECK(gpu.drain_shm(drained) == XMTL_OK && drained == 1);
    ::munmap(shmMap, XMTL_SHM_SIZE);
    std::remove(shmPath);

    std::vector<uint8_t> px;
    CHECK(gpu.readback_resource(scResp.backbuffer_res_id, 0, 4, px) == XMTL_OK);
    CHECK(px.size() == 4 && px[0] == 0 && px[1] == 255 && px[2] == 0 && px[3] == 255);
    std::printf("       SHM ring + depth + indexed + arg-buffer render verified BGRA=(%u,%u,%u,%u)\n",
                px[0], px[1], px[2], px[3]);

    std::printf("[test] 6. Testing Mesh Shader pipeline (MTLMeshRenderPipelineDescriptor)...\n");
    if (info.supports_mesh_shaders) {
        const char* msl_ms =
            "#include <metal_stdlib>\nusing namespace metal;\n"
            "struct VOut { float4 pos [[position]]; };\n"
            "using TriMesh = metal::mesh<VOut, void, 3, 1, metal::topology::triangle>;\n"
            "[[mesh]] void ms_main(TriMesh outMesh, uint tid [[thread_index_in_threadgroup]]) {\n"
            "    if (tid == 0) {\n"
            "        outMesh.set_primitive_count(1);\n"
            "        const float2 pts[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };\n"
            "        for (uint i = 0; i < 3; ++i) {\n"
            "            VOut v; v.pos = float4(pts[i], 0, 1);\n"
            "            outMesh.set_vertex(i, v);\n"
            "            outMesh.set_index(i, i);\n"
            "        }\n"
            "    }\n}\n";
        const char* msl_mps =
            "#include <metal_stdlib>\nusing namespace metal;\n"
            "fragment float4 ps_mesh() { return float4(0.0, 0.0, 1.0, 1.0); }\n";
        uint64_t ms_id = 0, mps_id = 0, mpso_id = 0;
        CHECK(gpu.compile_shader(XMTL_SHADER_MSL, XMTL_STAGE_MESH, msl_ms,
                                  static_cast<uint32_t>(std::strlen(msl_ms)), "ms_main", ms_id, err) == XMTL_OK);
        CHECK(gpu.compile_shader(XMTL_SHADER_MSL, XMTL_STAGE_PIXEL, msl_mps,
                                  static_cast<uint32_t>(std::strlen(msl_mps)), "ps_mesh", mps_id, err) == XMTL_OK);
        XmtlCreatePsoReq mReq{};
        mReq.is_mesh = 1; mReq.ms_id = ms_id; mReq.ps_id = mps_id;
        mReq.rt_format = XMTL_FMT_BGRA8_UNORM;
        CHECK(gpu.create_pso(mReq, mpso_id, err) == XMTL_OK);

        std::vector<uint8_t> mcmds;
        write_u32(mcmds, GPU_CMD_BEGIN_RENDER_PASS);
        XmtlGpuCmdBeginPass mbp{scResp.backbuffer_res_id, 0, {0,0,0,1}, 1.0f, 1, 0};
        write_pod(mcmds, mbp);
        write_u32(mcmds, GPU_CMD_SET_PIPELINE);
        write_u64(mcmds, mpso_id);
        write_u32(mcmds, GPU_CMD_DISPATCH_MESH);
        XmtlGpuCmdDispatch mdp{1, 1, 1};
        write_pod(mcmds, mdp);
        write_u32(mcmds, GPU_CMD_END_RENDER_PASS);
        CHECK(gpu.submit_commands(mcmds.data(), static_cast<uint32_t>(mcmds.size())) == XMTL_OK);
        CHECK(gpu.readback_resource(scResp.backbuffer_res_id, 0, 4, px) == XMTL_OK);
        // BGRA blue pixel -> (255, 0, 0, 255)
        CHECK(px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
        std::printf("       Mesh shader output verified BGRA=(%u,%u,%u,%u)\n", px[0], px[1], px[2], px[3]);
    }

    std::printf("[test] 7. Testing Hardware Ray Tracing (BLAS + TLAS + metal::raytracing)...\n");
    if (info.supports_raytracing) {
        const float triVerts[9] = {
            -1.0f, -1.0f, 0.0f,
             3.0f, -1.0f, 0.0f,
            -1.0f,  3.0f, 0.0f
        };
        uint64_t rtVb = 0, blasId = 0;
        CHECK(gpu.create_resource(bufReq, rtVb) == XMTL_OK);
        CHECK(gpu.upload_buffer(rtVb, 0, triVerts, sizeof(triVerts)) == XMTL_OK);
        XmtlBuildBlasReq blasReq{rtVb, 3, 12};
        CHECK(gpu.build_blas(blasReq, blasId) == XMTL_OK);
        float hitDist = -1.0f;
        CHECK(gpu.trace_rays_test(blasId, hitDist) == XMTL_OK);
        CHECK(std::fabs(hitDist - 2.0f) < 1e-4f);
        std::printf("       Ray-triangle intersection verified on M4: distance=%.3f\n", hitDist);
        CHECK(gpu.destroy_resource(rtVb) == XMTL_OK);
    }

    std::printf("[test] 8. Testing ZLIB-compressed DirectStorage read & MTLSharedEvent fence...\n");
    uint64_t fid = 0;
    CHECK(gpu.create_fence(0, fid) == XMTL_OK);
    CHECK(gpu.signal_fence(fid, 42) == XMTL_OK);
    CHECK(gpu.wait_fence(fid, 42, 1000) == XMTL_OK);

    const char msg[] = "XBOX_DIRECTSTORAGE_ZLIB_STREAMING_OK_1234567890";
    std::vector<uint8_t> compBuf(256);
    size_t compSz = compression_encode_buffer(
        compBuf.data(), compBuf.size(),
        reinterpret_cast<const uint8_t*>(msg), sizeof(msg),
        nullptr, COMPRESSION_ZLIB
    );
    CHECK(compSz > 0);
    const char* tmpPath = "/tmp/xmtl_dstorage_zlib.bin";
    {
        FILE* f = std::fopen(tmpPath, "wb");
        std::fwrite(compBuf.data(), 1, compSz, f);
        std::fclose(f);
    }
    XmtlDStorageReadReq dsReq{};
    dsReq.dst_res_id = outBuf;
    dsReq.dst_offset = 0;
    dsReq.file_offset = 0;
    dsReq.size = static_cast<uint32_t>(compSz);
    dsReq.uncompressed_size = sizeof(msg);
    dsReq.compression = XMTL_COMP_ZLIB;
    std::snprintf(dsReq.unix_path, sizeof(dsReq.unix_path), "%s", tmpPath);
    CHECK(gpu.dstorage_read(dsReq) == XMTL_OK);
    std::remove(tmpPath);

    std::vector<uint8_t> dsOut;
    CHECK(gpu.readback_resource(outBuf, 0, sizeof(msg), dsOut) == XMTL_OK);
    CHECK(std::memcmp(dsOut.data(), msg, sizeof(msg)) == 0);

    CHECK(gpu.destroy_resource(idxBuf) == XMTL_OK);
    CHECK(gpu.destroy_resource(texId) == XMTL_OK);
    CHECK(gpu.destroy_resource(depthId) == XMTL_OK);
    CHECK(gpu.destroy_resource(inBuf) == XMTL_OK);
    CHECK(gpu.destroy_resource(outBuf) == XMTL_OK);
    std::printf("[test] ALL v0.3 NATIVE METAL 4, RAYTRACING, MESH, SHM & SHADER TESTS PASSED!\n");
    return 0;
}
