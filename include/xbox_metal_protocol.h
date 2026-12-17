#ifndef XBOX_METAL_PROTOCOL_H
#define XBOX_METAL_PROTOCOL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XMTL_MAGIC          0x584D544Cu /* 'XMTL' */
#define XMTL_PROTOCOL_VER   3u
#define XMTL_DEFAULT_PORT   27431u

typedef enum XmtlOpcode {
    OP_HELLO               = 1,
    OP_GET_ADAPTER_INFO    = 2,
    OP_CREATE_DEVICE       = 3,
    OP_DESTROY_DEVICE      = 4,
    OP_CREATE_SWAPCHAIN    = 5,
    OP_PRESENT             = 6,
    OP_CREATE_RESOURCE     = 7,
    OP_DESTROY_RESOURCE    = 8,
    OP_UPLOAD_BUFFER       = 9,
    OP_READBACK_RESOURCE   = 10,
    OP_CREATE_FENCE        = 11,
    OP_SIGNAL_FENCE        = 12,
    OP_WAIT_FENCE          = 13,
    OP_COMPILE_SHADER      = 14,
    OP_CREATE_PSO          = 15,
    OP_SUBMIT_CMDS         = 16,
    OP_DSTORAGE_READ       = 17,
    OP_POLL_GAMEINPUT      = 18,
    OP_MEMORY_STATS        = 19,
    OP_UPLOAD_TEXTURE      = 20,
    OP_TOUCH_RESOURCE      = 21,
    OP_AUDIO_SUBMIT_PCM    = 22,
    OP_ATTACH_SHM          = 23,
    OP_DRAIN_SHM           = 24,
    OP_BUILD_BLAS          = 25,
    OP_TRACE_RAYS_TEST     = 26,
    OP_BIND_DESC_TABLE     = 27,
    OP_SHUTDOWN            = 255
} XmtlOpcode;

typedef enum XmtlStatus {
    XMTL_OK                = 0,
    XMTL_ERR_INVALID_ARG   = -1,
    XMTL_ERR_OUT_OF_MEMORY = -2,
    XMTL_ERR_NOT_FOUND     = -3,
    XMTL_ERR_SHADER_FAIL   = -4,
    XMTL_ERR_IO            = -5,
    XMTL_ERR_INTERNAL      = -6
} XmtlStatus;

typedef enum XmtlShaderFormat {
    XMTL_SHADER_MSL        = 0,
    XMTL_SHADER_DXBC       = 1,
    XMTL_SHADER_DXIL       = 2,
    XMTL_SHADER_RDNA2      = 3
} XmtlShaderFormat;

typedef enum XmtlShaderStage {
    XMTL_STAGE_VERTEX      = 0,
    XMTL_STAGE_PIXEL       = 1,
    XMTL_STAGE_COMPUTE     = 2,
    XMTL_STAGE_MESH        = 3,
    XMTL_STAGE_AMPLIFY     = 4
} XmtlShaderStage;

typedef enum XmtlResourceKind {
    XMTL_RES_BUFFER        = 0,
    XMTL_RES_TEXTURE_2D    = 1
} XmtlResourceKind;

typedef enum XmtlResFlags {
    XMTL_RES_FLAG_NONE       = 0,
    XMTL_RES_FLAG_EVICTABLE  = 1u << 0,
    XMTL_RES_FLAG_DEPTH      = 1u << 1,
    XMTL_RES_FLAG_RT         = 1u << 2
} XmtlResFlags;

typedef enum XmtlCompressionFormat {
    XMTL_COMP_NONE         = 0,
    XMTL_COMP_ZLIB         = 1,
    XMTL_COMP_LZ4          = 2,
    XMTL_COMP_LZFSE        = 3
} XmtlCompressionFormat;

typedef enum XmtlPixelFormat {
    XMTL_FMT_UNKNOWN       = 0,
    XMTL_FMT_RGBA8_UNORM   = 28,
    XMTL_FMT_BGRA8_UNORM   = 87,
    XMTL_FMT_RGBA16_FLOAT  = 10,
    XMTL_FMT_R32_FLOAT     = 41,
    XMTL_FMT_D32_FLOAT     = 40
} XmtlPixelFormat;

typedef enum XmtlDescType {
    XMTL_DESC_CBV = 0,
    XMTL_DESC_SRV = 1,
    XMTL_DESC_UAV = 2
} XmtlDescType;

/* Sub-commands serialized inside OP_SUBMIT_CMDS payload */
typedef enum XmtlGpuCmdType {
    GPU_CMD_BEGIN_RENDER_PASS = 1,
    GPU_CMD_END_RENDER_PASS   = 2,
    GPU_CMD_SET_PIPELINE      = 3,
    GPU_CMD_SET_VERTEX_BUF    = 4,
    GPU_CMD_SET_ROOT_CONST    = 5,
    GPU_CMD_DRAW_INSTANCED    = 6,
    GPU_CMD_DISPATCH          = 7,
    GPU_CMD_DISPATCH_MESH     = 8,
    GPU_CMD_COPY_BUFFER       = 9,
    GPU_CMD_BARRIER           = 10,
    GPU_CMD_SET_INDEX_BUF     = 11,
    GPU_CMD_DRAW_INDEXED      = 12,
    GPU_CMD_SET_TEXTURE       = 13,
    GPU_CMD_SET_VIEWPORT      = 14,
    GPU_CMD_SET_SCISSOR       = 15,
    GPU_CMD_SET_ROOT_CBV      = 16,
    GPU_CMD_SET_DESC_TABLE    = 17
} XmtlGpuCmdType;

#pragma pack(push, 1)
typedef struct XmtlMsgHeader {
    uint32_t magic;
    uint16_t version;
    uint16_t opcode;
    uint32_t seq_id;
    int32_t  status;
    uint32_t payload_len;
} XmtlMsgHeader;

typedef struct XmtlAdapterInfo {
    char     device_name[128];
    uint64_t unified_memory_bytes;
    uint64_t recommended_vram_budget;
    uint64_t current_vram_used;
    uint32_t gpu_core_count;
    uint32_t metal_major_version;
    uint32_t supports_mesh_shaders;
    uint32_t supports_raytracing;
    uint32_t supports_fast_io;
    uint32_t supports_metalfx;
    uint32_t vendor_id;
    uint32_t device_id;
} XmtlAdapterInfo;

typedef struct XmtlMemoryStats {
    uint64_t vram_budget;
    uint64_t vram_used;
    uint64_t live_resource_count;
    uint64_t lru_evictions_count;
    uint64_t lru_bytes_evicted;
} XmtlMemoryStats;

typedef struct XmtlAttachShmReq {
    char     unix_path[256];
    uint32_t size;
} XmtlAttachShmReq;

typedef struct XmtlCreateSwapchainReq {
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t buffer_count;
    uint32_t headless;
    char     title[64];
} XmtlCreateSwapchainReq;

typedef struct XmtlCreateSwapchainResp {
    uint64_t swapchain_id;
    uint64_t backbuffer_res_id;
} XmtlCreateSwapchainResp;

typedef struct XmtlCreateResourceReq {
    uint32_t kind;
    uint32_t format;
    uint64_t width;
    uint32_t height;
    uint32_t mip_levels;
    uint32_t usage_flags;
    uint32_t is_xbox_xmem;
} XmtlCreateResourceReq;

typedef struct XmtlUploadBufferReq {
    uint64_t res_id;
    uint64_t offset;
    uint32_t size;
} XmtlUploadBufferReq;

typedef struct XmtlUploadTextureReq {
    uint64_t res_id;
    uint32_t width;
    uint32_t height;
    uint32_t bytes_per_row;
    uint32_t mip_level;
    uint32_t data_size;
} XmtlUploadTextureReq;

typedef struct XmtlReadbackReq {
    uint64_t res_id;
    uint64_t offset;
    uint32_t size;
} XmtlReadbackReq;

typedef struct XmtlSignalWaitFenceReq {
    uint64_t fence_id;
    uint64_t value;
    uint32_t timeout_ms;
} XmtlSignalWaitFenceReq;

typedef struct XmtlCompileShaderReq {
    uint32_t format;
    uint32_t stage;
    uint32_t code_size;
    char     entry_point[64];
} XmtlCompileShaderReq;

typedef struct XmtlCreatePsoReq {
    uint32_t is_compute;
    uint32_t is_mesh;
    uint64_t vs_or_cs_id;
    uint64_t ps_id;
    uint64_t ms_id;
    uint32_t rt_format;
    uint32_t depth_format;
    uint32_t enable_depth_test;
    uint32_t enable_depth_write;
} XmtlCreatePsoReq;

typedef struct XmtlDescriptorEntry {
    uint32_t desc_type; /* XmtlDescType */
    uint64_t res_id;
    uint64_t offset;
    uint32_t size;
} XmtlDescriptorEntry;

typedef struct XmtlBindDescTableReq {
    uint64_t table_id; /* 0 = allocate new */
    uint32_t count;
    XmtlDescriptorEntry entries[16];
} XmtlBindDescTableReq;

typedef struct XmtlBuildBlasReq {
    uint64_t vertex_res_id;
    uint32_t vertex_count;
    uint32_t vertex_stride;
} XmtlBuildBlasReq;

typedef struct XmtlGpuCmdBeginPass {
    uint64_t target_res_id;
    uint64_t depth_res_id;
    float    clear_rgba[4];
    float    clear_depth;
    uint8_t  should_clear;
    uint8_t  should_clear_depth;
} XmtlGpuCmdBeginPass;

typedef struct XmtlGpuCmdSetVertexBuf {
    uint32_t slot;
    uint64_t res_id;
    uint64_t offset;
    uint32_t stride;
} XmtlGpuCmdSetVertexBuf;

typedef struct XmtlGpuCmdSetIndexBuf {
    uint64_t res_id;
    uint64_t offset;
    uint32_t index_format;
} XmtlGpuCmdSetIndexBuf;

typedef struct XmtlGpuCmdSetTexture {
    uint32_t slot;
    uint64_t res_id;
    uint32_t sampler_filter;
} XmtlGpuCmdSetTexture;

typedef struct XmtlGpuCmdSetRootConst {
    uint32_t slot;
    uint32_t num_32bit_values;
    uint32_t values[16];
} XmtlGpuCmdSetRootConst;

typedef struct XmtlGpuCmdSetRootCbv {
    uint32_t slot;
    uint64_t res_id;
    uint64_t offset;
} XmtlGpuCmdSetRootCbv;

typedef struct XmtlGpuCmdSetDescTable {
    uint32_t slot;
    uint64_t table_id;
} XmtlGpuCmdSetDescTable;

typedef struct XmtlGpuCmdViewport {
    float x, y, width, height, min_depth, max_depth;
} XmtlGpuCmdViewport;

typedef struct XmtlGpuCmdScissor {
    uint32_t x, y, width, height;
} XmtlGpuCmdScissor;

typedef struct XmtlGpuCmdDraw {
    uint32_t vertex_count;
    uint32_t instance_count;
    uint32_t start_vertex;
    uint32_t start_instance;
} XmtlGpuCmdDraw;

typedef struct XmtlGpuCmdDrawIndexed {
    uint32_t index_count;
    uint32_t instance_count;
    uint32_t start_index;
    int32_t  base_vertex;
    uint32_t start_instance;
} XmtlGpuCmdDrawIndexed;

typedef struct XmtlGpuCmdDispatch {
    uint32_t tg_x;
    uint32_t tg_y;
    uint32_t tg_z;
} XmtlGpuCmdDispatch;

typedef struct XmtlGpuCmdCopyBuf {
    uint64_t dst_id;
    uint64_t dst_offset;
    uint64_t src_id;
    uint64_t src_offset;
    uint64_t size;
} XmtlGpuCmdCopyBuf;

typedef struct XmtlDStorageReadReq {
    uint64_t dst_res_id;
    uint64_t dst_offset;
    uint64_t file_offset;
    uint32_t size;
    uint32_t uncompressed_size;
    uint32_t compression; /* XmtlCompressionFormat */
    char     unix_path[512];
} XmtlDStorageReadReq;

typedef struct XmtlAudioPcmReq {
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t bits_per_sample;
    uint32_t data_size;
} XmtlAudioPcmReq;

typedef struct XmtlGameInputState {
    uint32_t connected_count;
    uint32_t buttons_mask;
    float    left_stick_x;
    float    left_stick_y;
    float    right_stick_x;
    float    right_stick_y;
    float    left_trigger;
    float    right_trigger;
} XmtlGameInputState;
#pragma pack(pop)

#ifdef __cplusplus
}
#endif

#endif /* XBOX_METAL_PROTOCOL_H */
