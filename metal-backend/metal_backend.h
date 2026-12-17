#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "../include/xbox_metal_protocol.h"

namespace xmtl {

class MetalBackend {
public:
    MetalBackend();
    ~MetalBackend();

    MetalBackend(const MetalBackend&) = delete;
    MetalBackend& operator=(const MetalBackend&) = delete;

    bool initialize(uint64_t override_budget_mb = 0);
    XmtlAdapterInfo adapter_info() const;
    XmtlMemoryStats memory_stats() const;

    XmtlStatus create_swapchain(const XmtlCreateSwapchainReq& req, XmtlCreateSwapchainResp& resp);
    XmtlStatus present(uint64_t swapchain_id);

    XmtlStatus create_resource(const XmtlCreateResourceReq& req, uint64_t& out_res_id);
    XmtlStatus destroy_resource(uint64_t res_id);
    XmtlStatus touch_resource(uint64_t res_id);
    XmtlStatus upload_buffer(uint64_t res_id, uint64_t offset, const void* data, uint32_t size);
    XmtlStatus upload_texture(const XmtlUploadTextureReq& req, const void* data);
    XmtlStatus readback_resource(uint64_t res_id, uint64_t offset, uint32_t size, std::vector<uint8_t>& out_data);

    XmtlStatus bind_descriptor_table(const XmtlBindDescTableReq& req, uint64_t& out_table_id);

    XmtlStatus create_fence(uint64_t initial_value, uint64_t& out_fence_id);
    XmtlStatus signal_fence(uint64_t fence_id, uint64_t value);
    XmtlStatus wait_fence(uint64_t fence_id, uint64_t value, uint32_t timeout_ms);

    XmtlStatus compile_shader(
        XmtlShaderFormat format,
        XmtlShaderStage stage,
        const void* code,
        uint32_t code_size,
        const std::string& entry_point,
        uint64_t& out_shader_id,
        std::string& out_error
    );

    XmtlStatus create_pso(const XmtlCreatePsoReq& req, uint64_t& out_pso_id, std::string& out_error);
    XmtlStatus submit_commands(const uint8_t* cmd_stream, uint32_t stream_len);

    XmtlStatus build_blas(const XmtlBuildBlasReq& req, uint64_t& out_blas_id);
    XmtlStatus trace_rays_test(uint64_t blas_id, float& out_hit_distance);

    XmtlStatus dstorage_read(const XmtlDStorageReadReq& req);
    XmtlStatus submit_audio_pcm(const XmtlAudioPcmReq& req, const void* pcm_data);
    XmtlGameInputState poll_gameinput();

    XmtlStatus attach_shm(const char* unix_path, uint32_t size);
    XmtlStatus drain_shm(uint32_t& out_packets_processed);

private:
    struct Impl;
    Impl* impl_;
};

/// Run the TCP loopback + SHM IPC server for x86_64 Wine/CrossOver shim DLLs.
int run_host_daemon(uint16_t port, bool allow_gui_window);

} // namespace xmtl
