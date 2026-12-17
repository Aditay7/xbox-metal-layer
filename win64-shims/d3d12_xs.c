#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xmtl_win_client.h"

/* Export Agility SDK markers for games like GTA V Enhanced / GDK titles */
__declspec(dllexport) const UINT D3D12SDKVersion = 614;
__declspec(dllexport) const char* D3D12SDKPath = ".\\D3D12\\";

/* Minimal ABI-compatible D3D12 / DXGI structs */
typedef struct XDXGI_SAMPLE_DESC {
    UINT Count;
    UINT Quality;
} XDXGI_SAMPLE_DESC;

typedef struct XDXGI_SWAP_CHAIN_DESC1 {
    UINT Width;
    UINT Height;
    UINT Format;
    BOOL Stereo;
    XDXGI_SAMPLE_DESC SampleDesc;
    UINT BufferUsage;
    UINT BufferCount;
    UINT Scaling;
    UINT SwapEffect;
    UINT AlphaMode;
    UINT Flags;
} XDXGI_SWAP_CHAIN_DESC1;

typedef struct XDXGI_ADAPTER_DESC1 {
    WCHAR Description[128];
    UINT VendorId;
    UINT DeviceId;
    UINT SubSysId;
    UINT Revision;
    SIZE_T DedicatedVideoMemory;
    SIZE_T DedicatedSystemMemory;
    SIZE_T SharedSystemMemory;
    LUID AdapterLuid;
    UINT Flags;
} XDXGI_ADAPTER_DESC1;

typedef struct XD3D12_RESOURCE_DESC {
    UINT Dimension;
    UINT64 Alignment;
    UINT64 Width;
    UINT Height;
    UINT16 DepthOrArraySize;
    UINT16 MipLevels;
    UINT Format;
    XDXGI_SAMPLE_DESC SampleDesc;
    UINT Layout;
    UINT Flags;
} XD3D12_RESOURCE_DESC;

typedef struct XD3D12_HEAP_PROPERTIES {
    UINT Type;
    UINT CPUPageProperty;
    UINT MemoryPoolPreference;
    UINT CreationNodeMask;
    UINT VisibleNodeMask;
} XD3D12_HEAP_PROPERTIES;

typedef struct XD3D12_SHADER_BYTECODE {
    const void* pShaderBytecode;
    SIZE_T BytecodeLength;
} XD3D12_SHADER_BYTECODE;

typedef struct XD3D12_GRAPHICS_PSO_DESC {
    void* pRootSignature;
    XD3D12_SHADER_BYTECODE VS;
    XD3D12_SHADER_BYTECODE PS;
    XD3D12_SHADER_BYTECODE DS;
    XD3D12_SHADER_BYTECODE HS;
    XD3D12_SHADER_BYTECODE GS;
    uint8_t StreamOutput[24];
    uint8_t BlendState[328];
    UINT SampleMask;
    uint8_t RasterizerState[40];
    uint8_t DepthStencilState[56];
    const void* InputLayout[2];
    UINT IBStripCutValue;
    UINT PrimitiveTopologyType;
    UINT NumRenderTargets;
    UINT RTVFormats[8];
    UINT DSVFormat;
    XDXGI_SAMPLE_DESC SampleDesc;
    UINT NodeMask;
    XD3D12_SHADER_BYTECODE CachedPSO;
    UINT Flags;
} XD3D12_GRAPHICS_PSO_DESC;

typedef struct XD3D12_COMPUTE_PSO_DESC {
    void* pRootSignature;
    XD3D12_SHADER_BYTECODE CS;
    UINT NodeMask;
    XD3D12_SHADER_BYTECODE CachedPSO;
    UINT Flags;
} XD3D12_COMPUTE_PSO_DESC;

typedef struct XD3D12_VERTEX_BUFFER_VIEW {
    UINT64 BufferLocation;
    UINT SizeInBytes;
    UINT StrideInBytes;
} XD3D12_VERTEX_BUFFER_VIEW;

typedef struct XD3D12_CPU_DESCRIPTOR_HANDLE {
    SIZE_T ptr;
} XD3D12_CPU_DESCRIPTOR_HANDLE;

typedef struct XD3D12_GPU_DESCRIPTOR_HANDLE {
    UINT64 ptr;
} XD3D12_GPU_DESCRIPTOR_HANDLE;

typedef struct XComObj {
    void** vtbl;
    LONG ref_count;
} XComObj;

typedef struct XAdapterObj {
    XComObj base;
    XmtlAdapterInfo info;
} XAdapterObj;

typedef struct XSwapChainObj {
    XComObj base;
    uint64_t swapchain_id;
    uint64_t backbuffer_res_id;
    uint32_t width;
    uint32_t height;
    uint32_t format;
} XSwapChainObj;

typedef struct XResourceObj {
    XComObj base;
    uint64_t res_id;
    uint64_t byte_size;
    uint32_t kind;
    void* cpu_shadow;
} XResourceObj;

typedef struct XFenceObj {
    XComObj base;
    uint64_t fence_id;
    uint64_t last_value;
} XFenceObj;

typedef struct XPsoObj {
    XComObj base;
    uint64_t pso_id;
    uint32_t is_compute;
} XPsoObj;

typedef struct XCmdListObj {
    XComObj base;
    uint8_t* cmd_buf;
    uint32_t cmd_len;
    uint32_t cmd_cap;
    uint8_t  in_render_pass;
    uint64_t active_rt_res_id;
    uint64_t active_depth_res_id;
} XCmdListObj;

typedef struct XD3D12_INDEX_BUFFER_VIEW {
    UINT64 BufferLocation;
    UINT SizeInBytes;
    UINT Format; /* 42=R32_UINT, 57=R16_UINT */
} XD3D12_INDEX_BUFFER_VIEW;

typedef struct XD3D12_VIEWPORT {
    float TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth;
} XD3D12_VIEWPORT;

typedef struct XD3D12_RECT {
    LONG left, top, right, bottom;
} XD3D12_RECT;

static HRESULT WINAPI xcom_qi(void* self, const void* riid, void** ppv) {
    (void)riid;
    if (!ppv) return E_POINTER;
    *ppv = self;
    InterlockedIncrement(&((XComObj*)self)->ref_count);
    return S_OK;
}

static ULONG WINAPI xcom_addref(void* self) {
    return (ULONG)InterlockedIncrement(&((XComObj*)self)->ref_count);
}

static ULONG WINAPI xcom_release(void* self) {
    XComObj* obj = (XComObj*)self;
    LONG r = InterlockedDecrement(&obj->ref_count);
    if (r <= 0) {
        HeapFree(GetProcessHeap(), 0, obj);
        return 0;
    }
    return (ULONG)r;
}

static ULONG WINAPI xres_release(void* self) {
    XResourceObj* r = (XResourceObj*)self;
    LONG n = InterlockedDecrement(&r->base.ref_count);
    if (n <= 0) {
        if (r->res_id) {
            xmtl_rpc_call(OP_DESTROY_RESOURCE, &r->res_id, sizeof(r->res_id), NULL, 0, NULL);
        }
        if (r->cpu_shadow) _aligned_free(r->cpu_shadow);
        HeapFree(GetProcessHeap(), 0, r);
        return 0;
    }
    return (ULONG)n;
}

static ULONG WINAPI xcmd_release(void* self) {
    XCmdListObj* c = (XCmdListObj*)self;
    LONG n = InterlockedDecrement(&c->base.ref_count);
    if (n <= 0) {
        if (c->cmd_buf) HeapFree(GetProcessHeap(), 0, c->cmd_buf);
        HeapFree(GetProcessHeap(), 0, c);
        return 0;
    }
    return (ULONG)n;
}

static HRESULT WINAPI stub_hr_0(void* self) { (void)self; return S_OK; }
static UINT WINAPI stub_uint_1(void* self) { (void)self; return 1; }

static void cmd_append(XCmdListObj* cl, const void* data, uint32_t len) {
    if (cl->cmd_len + len > cl->cmd_cap) {
        uint32_t new_cap = cl->cmd_cap ? cl->cmd_cap * 2 : 4096;
        while (new_cap < cl->cmd_len + len) new_cap *= 2;
        uint8_t* nb = (uint8_t*)(cl->cmd_buf
            ? HeapReAlloc(GetProcessHeap(), 0, cl->cmd_buf, new_cap)
            : HeapAlloc(GetProcessHeap(), 0, new_cap));
        if (!nb) return;
        cl->cmd_buf = nb;
        cl->cmd_cap = new_cap;
    }
    memcpy(cl->cmd_buf + cl->cmd_len, data, len);
    cl->cmd_len += len;
}

static void cmd_append_u32(XCmdListObj* cl, uint32_t v) { cmd_append(cl, &v, sizeof(v)); }
static void cmd_append_u64(XCmdListObj* cl, uint64_t v) { cmd_append(cl, &v, sizeof(v)); }

/* ---- ID3D12Resource ---- */
static void* g_res_vtbl[16];

static HRESULT WINAPI res_map(void* self, UINT subresource, const void* readRange, void** ppData) {
    (void)subresource;
    (void)readRange;
    XResourceObj* r = (XResourceObj*)self;
    if (!ppData) return E_POINTER;
    if (!r->cpu_shadow) {
        r->cpu_shadow = _aligned_malloc((size_t)(r->byte_size ? r->byte_size : 256), 64);
        if (!r->cpu_shadow) return E_OUTOFMEMORY;
        memset(r->cpu_shadow, 0, (size_t)r->byte_size);
    }
    *ppData = r->cpu_shadow;
    return S_OK;
}

static void WINAPI res_unmap(void* self, UINT subresource, const void* writtenRange) {
    (void)subresource;
    (void)writtenRange;
    XResourceObj* r = (XResourceObj*)self;
    if (!r->cpu_shadow || r->kind != XMTL_RES_BUFFER) return;
    uint32_t sz = (uint32_t)r->byte_size;
    uint8_t* pkt = (uint8_t*)HeapAlloc(GetProcessHeap(), 0, sizeof(XmtlUploadBufferReq) + sz);
    if (!pkt) return;
    XmtlUploadBufferReq req;
    req.res_id = r->res_id;
    req.offset = 0;
    req.size = sz;
    memcpy(pkt, &req, sizeof(req));
    memcpy(pkt + sizeof(req), r->cpu_shadow, sz);
    xmtl_shm_enqueue(OP_UPLOAD_BUFFER, pkt, sizeof(req) + sz);
    HeapFree(GetProcessHeap(), 0, pkt);
}

static UINT64 WINAPI res_get_gpu_va(void* self) {
    XResourceObj* r = (XResourceObj*)self;
    return r->res_id << 20;
}

static XResourceObj* make_resource_obj(uint64_t res_id, uint64_t byte_size, uint32_t kind) {
    XResourceObj* r = (XResourceObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XResourceObj));
    if (!r) return NULL;
    r->base.vtbl = g_res_vtbl;
    r->base.ref_count = 1;
    r->res_id = res_id;
    r->byte_size = byte_size;
    r->kind = kind;
    return r;
}

/* ---- ID3D12Fence ---- */
static void* g_fence_vtbl[16];

static UINT64 WINAPI fence_get_completed(void* self) {
    return ((XFenceObj*)self)->last_value;
}

static HRESULT WINAPI fence_set_event(void* self, UINT64 value, HANDLE hEvent) {
    XFenceObj* f = (XFenceObj*)self;
    XmtlSignalWaitFenceReq req;
    req.fence_id = f->fence_id;
    req.value = value;
    req.timeout_ms = 5000;
    int32_t st = xmtl_rpc_call(OP_WAIT_FENCE, &req, sizeof(req), NULL, 0, NULL);
    if (st == XMTL_OK) f->last_value = value;
    if (hEvent) SetEvent(hEvent);
    return st == XMTL_OK ? S_OK : E_FAIL;
}

static HRESULT WINAPI fence_signal(void* self, UINT64 value) {
    XFenceObj* f = (XFenceObj*)self;
    XmtlSignalWaitFenceReq req;
    req.fence_id = f->fence_id;
    req.value = value;
    req.timeout_ms = 0;
    int32_t st = xmtl_rpc_call(OP_SIGNAL_FENCE, &req, sizeof(req), NULL, 0, NULL);
    if (st == XMTL_OK) f->last_value = value;
    return st == XMTL_OK ? S_OK : E_FAIL;
}

/* ---- ID3D12GraphicsCommandList ---- */
static void* g_cmdlist_vtbl[64];

static HRESULT WINAPI cl_close(void* self) {
    XCmdListObj* cl = (XCmdListObj*)self;
    if (cl->in_render_pass) {
        cmd_append_u32(cl, GPU_CMD_END_RENDER_PASS);
        cl->in_render_pass = 0;
    }
    return S_OK;
}

static HRESULT WINAPI cl_reset(void* self, void* alloc, void* initialState) {
    (void)alloc;
    XCmdListObj* cl = (XCmdListObj*)self;
    cl->cmd_len = 0;
    cl->in_render_pass = 0;
    if (initialState) {
        XPsoObj* pso = (XPsoObj*)initialState;
        cmd_append_u32(cl, GPU_CMD_SET_PIPELINE);
        cmd_append_u64(cl, pso->pso_id);
    }
    return S_OK;
}

static void WINAPI cl_draw_instanced(void* self, UINT vtxCount, UINT instCount, UINT startVtx, UINT startInst) {
    XCmdListObj* cl = (XCmdListObj*)self;
    XmtlGpuCmdDraw d;
    d.vertex_count = vtxCount;
    d.instance_count = instCount;
    d.start_vertex = startVtx;
    d.start_instance = startInst;
    cmd_append_u32(cl, GPU_CMD_DRAW_INSTANCED);
    cmd_append(cl, &d, sizeof(d));
}

static void WINAPI cl_draw_indexed_instanced(void* self, UINT idxCount, UINT instCount, UINT startIdx, INT baseVtx, UINT startInst) {
    XCmdListObj* cl = (XCmdListObj*)self;
    XmtlGpuCmdDrawIndexed di;
    di.index_count = idxCount;
    di.instance_count = instCount;
    di.start_index = startIdx;
    di.base_vertex = baseVtx;
    di.start_instance = startInst;
    cmd_append_u32(cl, GPU_CMD_DRAW_INDEXED);
    cmd_append(cl, &di, sizeof(di));
}

static void WINAPI cl_set_root_32bit_consts(void* self, UINT rootIdx, UINT num32, const void* pSrc, UINT destOffset) {
    (void)destOffset;
    XCmdListObj* cl = (XCmdListObj*)self;
    if (num32 > 16) num32 = 16;
    XmtlGpuCmdSetRootConst rc;
    memset(&rc, 0, sizeof(rc));
    rc.slot = rootIdx;
    rc.num_32bit_values = num32;
    if (pSrc && num32 > 0) memcpy(rc.values, pSrc, num32 * 4);
    cmd_append_u32(cl, GPU_CMD_SET_ROOT_CONST);
    cmd_append(cl, &rc, sizeof(rc));
}

static void WINAPI cl_set_viewports(void* self, UINT num, const XD3D12_VIEWPORT* vps) {
    XCmdListObj* cl = (XCmdListObj*)self;
    if (num > 0 && vps) {
        XmtlGpuCmdViewport vp = { vps[0].TopLeftX, vps[0].TopLeftY, vps[0].Width, vps[0].Height, vps[0].MinDepth, vps[0].MaxDepth };
        cmd_append_u32(cl, GPU_CMD_SET_VIEWPORT);
        cmd_append(cl, &vp, sizeof(vp));
    }
}

static void WINAPI cl_set_scissors(void* self, UINT num, const XD3D12_RECT* rects) {
    XCmdListObj* cl = (XCmdListObj*)self;
    if (num > 0 && rects) {
        XmtlGpuCmdScissor sc;
        sc.x = (uint32_t)(rects[0].left > 0 ? rects[0].left : 0);
        sc.y = (uint32_t)(rects[0].top > 0 ? rects[0].top : 0);
        sc.width = (uint32_t)(rects[0].right > rects[0].left ? (rects[0].right - rects[0].left) : 0);
        sc.height = (uint32_t)(rects[0].bottom > rects[0].top ? (rects[0].bottom - rects[0].top) : 0);
        cmd_append_u32(cl, GPU_CMD_SET_SCISSOR);
        cmd_append(cl, &sc, sizeof(sc));
    }
}

static void WINAPI cl_set_index_buffer(void* self, const XD3D12_INDEX_BUFFER_VIEW* view) {
    XCmdListObj* cl = (XCmdListObj*)self;
    if (!view) return;
    XmtlGpuCmdSetIndexBuf ib;
    ib.res_id = view->BufferLocation >> 20;
    ib.offset = 0;
    ib.index_format = (view->Format == 42) ? 1u : 0u;
    cmd_append_u32(cl, GPU_CMD_SET_INDEX_BUF);
    cmd_append(cl, &ib, sizeof(ib));
}

static void WINAPI cl_copy_buffer(void* self, void* dst, UINT64 dstOff, void* src, UINT64 srcOff, UINT64 numBytes) {
    XCmdListObj* cl = (XCmdListObj*)self;
    XmtlGpuCmdCopyBuf cp;
    cp.dst_id = ((XResourceObj*)dst)->res_id;
    cp.dst_offset = dstOff;
    cp.src_id = ((XResourceObj*)src)->res_id;
    cp.src_offset = srcOff;
    cp.size = numBytes;
    cmd_append_u32(cl, GPU_CMD_COPY_BUFFER);
    cmd_append(cl, &cp, sizeof(cp));
}

static void WINAPI cl_set_pso(void* self, void* psoObj) {
    XCmdListObj* cl = (XCmdListObj*)self;
    XPsoObj* p = (XPsoObj*)psoObj;
    cmd_append_u32(cl, GPU_CMD_SET_PIPELINE);
    cmd_append_u64(cl, p->pso_id);
}

static void WINAPI cl_set_vertex_buffers(void* self, UINT startSlot, UINT numViews, const XD3D12_VERTEX_BUFFER_VIEW* views) {
    XCmdListObj* cl = (XCmdListObj*)self;
    for (UINT i = 0; i < numViews; ++i) {
        XmtlGpuCmdSetVertexBuf vb;
        vb.slot = startSlot + i;
        vb.res_id = views[i].BufferLocation >> 20;
        vb.offset = 0;
        vb.stride = views[i].StrideInBytes;
        cmd_append_u32(cl, GPU_CMD_SET_VERTEX_BUF);
        cmd_append(cl, &vb, sizeof(vb));
    }
}

static void WINAPI cl_set_render_targets(void* self, UINT numRT, const XD3D12_CPU_DESCRIPTOR_HANDLE* rts, BOOL single, const XD3D12_CPU_DESCRIPTOR_HANDLE* dsv) {
    (void)single;
    XCmdListObj* cl = (XCmdListObj*)self;
    if (numRT > 0 && rts && rts[0].ptr) {
        cl->active_rt_res_id = (uint64_t)rts[0].ptr;
    }
    cl->active_depth_res_id = (dsv && dsv->ptr) ? (uint64_t)dsv->ptr : 0;
}

static void WINAPI cl_clear_rtv(void* self, XD3D12_CPU_DESCRIPTOR_HANDLE rtv, const float color[4], UINT numRects, const void* rects) {
    (void)numRects;
    (void)rects;
    XCmdListObj* cl = (XCmdListObj*)self;
    if (cl->in_render_pass) {
        cmd_append_u32(cl, GPU_CMD_END_RENDER_PASS);
    }
    XmtlGpuCmdBeginPass bp;
    memset(&bp, 0, sizeof(bp));
    bp.target_res_id = rtv.ptr ? (uint64_t)rtv.ptr : cl->active_rt_res_id;
    bp.depth_res_id = cl->active_depth_res_id;
    for (int i = 0; i < 4; ++i) bp.clear_rgba[i] = color ? color[i] : 0.0f;
    bp.clear_depth = 1.0f;
    bp.should_clear = 1;
    bp.should_clear_depth = (bp.depth_res_id != 0) ? 1 : 0;
    cmd_append_u32(cl, GPU_CMD_BEGIN_RENDER_PASS);
    cmd_append(cl, &bp, sizeof(bp));
    cl->in_render_pass = 1;
}

static void WINAPI cl_noop(void* self) { (void)self; }

/* ---- ID3D12CommandQueue ---- */
static void* g_queue_vtbl[20];

static void WINAPI cq_execute_lists(void* self, UINT count, void* const* lists) {
    (void)self;
    for (UINT i = 0; i < count; ++i) {
        XCmdListObj* cl = (XCmdListObj*)lists[i];
        if (cl && cl->cmd_len > 0) {
            xmtl_shm_enqueue(OP_SUBMIT_CMDS, cl->cmd_buf, cl->cmd_len);
        }
    }
    xmtl_shm_flush();
}

static HRESULT WINAPI cq_signal(void* self, void* fenceObj, UINT64 val) {
    (void)self;
    return fence_signal(fenceObj, val);
}

/* ---- ID3D12DescriptorHeap ---- */
static void* g_heap_vtbl[12];
typedef struct XDescHeapObj {
    XComObj base;
    uint64_t base_handle;
    uint32_t count;
    XmtlDescriptorEntry entries[16];
    uint64_t host_table_id;
} XDescHeapObj;

static XDescHeapObj* g_last_desc_heap = NULL;

static XD3D12_CPU_DESCRIPTOR_HANDLE WINAPI heap_cpu_start(void* self) {
    XD3D12_CPU_DESCRIPTOR_HANDLE h;
    h.ptr = (SIZE_T)self;
    return h;
}

static XD3D12_GPU_DESCRIPTOR_HANDLE WINAPI heap_gpu_start(void* self) {
    XD3D12_GPU_DESCRIPTOR_HANDLE h;
    h.ptr = (UINT64)(uintptr_t)self;
    return h;
}

static void WINAPI cl_set_gfx_root_desc_table(void* self, UINT slot, XD3D12_GPU_DESCRIPTOR_HANDLE baseDesc) {
    XCmdListObj* cl = (XCmdListObj*)self;
    XDescHeapObj* dh = (XDescHeapObj*)(uintptr_t)baseDesc.ptr;
    if (!dh) dh = g_last_desc_heap;
    if (!dh || dh->count == 0) return;

    XmtlBindDescTableReq req;
    memset(&req, 0, sizeof(req));
    req.table_id = dh->host_table_id;
    req.count = dh->count;
    memcpy(req.entries, dh->entries, dh->count * sizeof(XmtlDescriptorEntry));
    uint64_t tid = 0;
    if (xmtl_rpc_call(OP_BIND_DESC_TABLE, &req, sizeof(req), &tid, sizeof(tid), NULL) == XMTL_OK) {
        dh->host_table_id = tid;
        XmtlGpuCmdSetDescTable cmd = { slot, tid };
        cmd_append_u32(cl, GPU_CMD_SET_DESC_TABLE);
        cmd_append(cl, &cmd, sizeof(cmd));
    }
}

static void WINAPI cl_set_gfx_root_cbv(void* self, UINT slot, UINT64 gpuVa) {
    XCmdListObj* cl = (XCmdListObj*)self;
    XmtlGpuCmdSetRootCbv cbv = { slot, gpuVa >> 20, 0 };
    cmd_append_u32(cl, GPU_CMD_SET_ROOT_CBV);
    cmd_append(cl, &cbv, sizeof(cbv));
}

/* ---- ID3D12Device ---- */
static void* g_device_vtbl[48];

static HRESULT compile_bytecode_helper(const XD3D12_SHADER_BYTECODE* bc, uint32_t stage, uint64_t* out_id) {
    if (!bc || !bc->pShaderBytecode || bc->BytecodeLength == 0) return E_INVALIDARG;
    const uint8_t* ptr = (const uint8_t*)bc->pShaderBytecode;
    uint32_t fmt = XMTL_SHADER_MSL;
    const char* entry = (stage == XMTL_STAGE_VERTEX) ? "vs_main" :
                        (stage == XMTL_STAGE_PIXEL)  ? "ps_main" : "cs_main";
    if (bc->BytecodeLength >= 4 && memcmp(ptr, "DXBC", 4) == 0) fmt = XMTL_SHADER_DXBC;
    else if (bc->BytecodeLength >= 4 && memcmp(ptr, "RDNA", 4) == 0) {
        fmt = XMTL_SHADER_RDNA2;
        ptr += 4;
    }
    uint32_t code_len = (uint32_t)(bc->BytecodeLength - (ptr - (const uint8_t*)bc->pShaderBytecode));

    uint8_t* pkt = (uint8_t*)HeapAlloc(GetProcessHeap(), 0, sizeof(XmtlCompileShaderReq) + code_len);
    if (!pkt) return E_OUTOFMEMORY;
    XmtlCompileShaderReq req;
    memset(&req, 0, sizeof(req));
    req.format = fmt;
    req.stage = stage;
    req.code_size = code_len;
    snprintf(req.entry_point, sizeof(req.entry_point), "%s", entry);
    memcpy(pkt, &req, sizeof(req));
    memcpy(pkt + sizeof(req), ptr, code_len);

    uint32_t rlen = 0;
    int32_t st = xmtl_rpc_call(OP_COMPILE_SHADER, pkt, sizeof(req) + code_len, out_id, sizeof(uint64_t), &rlen);
    HeapFree(GetProcessHeap(), 0, pkt);
    return (st == XMTL_OK && rlen == sizeof(uint64_t)) ? S_OK : E_FAIL;
}

static HRESULT WINAPI dev_create_cmd_queue(void* self, const void* desc, const void* riid, void** ppv) {
    (void)self; (void)desc; (void)riid;
    XComObj* q = (XComObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XComObj));
    if (!q) return E_OUTOFMEMORY;
    q->vtbl = g_queue_vtbl;
    q->ref_count = 1;
    *ppv = q;
    return S_OK;
}

static HRESULT WINAPI dev_create_cmd_alloc(void* self, UINT type, const void* riid, void** ppv) {
    (void)self; (void)type; (void)riid;
    XComObj* a = (XComObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XComObj));
    if (!a) return E_OUTOFMEMORY;
    static void* alloc_vtbl[10] = { xcom_qi, xcom_addref, xcom_release, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0 };
    a->vtbl = alloc_vtbl;
    a->ref_count = 1;
    *ppv = a;
    return S_OK;
}

static HRESULT WINAPI dev_create_gfx_pso(void* self, const XD3D12_GRAPHICS_PSO_DESC* desc, const void* riid, void** ppv) {
    (void)self; (void)riid;
    uint64_t vs_id = 0, ps_id = 0;
    if (compile_bytecode_helper(&desc->VS, XMTL_STAGE_VERTEX, &vs_id) != S_OK) return E_FAIL;
    if (compile_bytecode_helper(&desc->PS, XMTL_STAGE_PIXEL, &ps_id) != S_OK) return E_FAIL;

    XmtlCreatePsoReq req;
    memset(&req, 0, sizeof(req));
    req.is_compute = 0;
    req.vs_or_cs_id = vs_id;
    req.ps_id = ps_id;
    req.rt_format = desc->RTVFormats[0] ? desc->RTVFormats[0] : XMTL_FMT_BGRA8_UNORM;
    req.depth_format = desc->DSVFormat;
    req.enable_depth_test = (desc->DSVFormat != 0) ? 1u : 0u;
    req.enable_depth_write = (desc->DSVFormat != 0) ? 1u : 0u;

    uint64_t pso_id = 0;
    if (xmtl_rpc_call(OP_CREATE_PSO, &req, sizeof(req), &pso_id, sizeof(pso_id), NULL) != XMTL_OK) return E_FAIL;

    XPsoObj* p = (XPsoObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XPsoObj));
    if (!p) return E_OUTOFMEMORY;
    static void* pso_vtbl[10] = { xcom_qi, xcom_addref, xcom_release, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0 };
    p->base.vtbl = pso_vtbl;
    p->base.ref_count = 1;
    p->pso_id = pso_id;
    p->is_compute = 0;
    *ppv = p;
    return S_OK;
}

static HRESULT WINAPI dev_create_compute_pso(void* self, const XD3D12_COMPUTE_PSO_DESC* desc, const void* riid, void** ppv) {
    (void)self; (void)riid;
    uint64_t cs_id = 0;
    if (compile_bytecode_helper(&desc->CS, XMTL_STAGE_COMPUTE, &cs_id) != S_OK) return E_FAIL;
    XmtlCreatePsoReq req;
    memset(&req, 0, sizeof(req));
    req.is_compute = 1;
    req.vs_or_cs_id = cs_id;
    uint64_t pso_id = 0;
    if (xmtl_rpc_call(OP_CREATE_PSO, &req, sizeof(req), &pso_id, sizeof(pso_id), NULL) != XMTL_OK) return E_FAIL;

    XPsoObj* p = (XPsoObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XPsoObj));
    if (!p) return E_OUTOFMEMORY;
    static void* pso_vtbl[10] = { xcom_qi, xcom_addref, xcom_release, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0 };
    p->base.vtbl = pso_vtbl;
    p->base.ref_count = 1;
    p->pso_id = pso_id;
    p->is_compute = 1;
    *ppv = p;
    return S_OK;
}

static HRESULT WINAPI dev_create_cmd_list(void* self, UINT nodeMask, UINT type, void* alloc, void* initState, const void* riid, void** ppv) {
    (void)self; (void)nodeMask; (void)type; (void)alloc; (void)riid;
    XCmdListObj* cl = (XCmdListObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XCmdListObj));
    if (!cl) return E_OUTOFMEMORY;
    cl->base.vtbl = g_cmdlist_vtbl;
    cl->base.ref_count = 1;
    if (initState) cl_reset(cl, alloc, initState);
    *ppv = cl;
    return S_OK;
}

static HRESULT WINAPI dev_create_desc_heap(void* self, const void* desc, const void* riid, void** ppv) {
    (void)self; (void)desc; (void)riid;
    XDescHeapObj* h = (XDescHeapObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XDescHeapObj));
    if (!h) return E_OUTOFMEMORY;
    h->base.vtbl = g_heap_vtbl;
    h->base.ref_count = 1;
    h->base_handle = (uint64_t)(uintptr_t)h;
    g_last_desc_heap = h;
    *ppv = h;
    return S_OK;
}

static UINT WINAPI dev_get_desc_inc(void* self, UINT type) { (void)self; (void)type; return 32; }

static HRESULT WINAPI dev_create_root_sig(void* self, UINT nodeMask, const void* blob, SIZE_T len, const void* riid, void** ppv) {
    (void)self; (void)nodeMask; (void)blob; (void)len; (void)riid;
    XComObj* rs = (XComObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XComObj));
    if (!rs) return E_OUTOFMEMORY;
    static void* rs_vtbl[10] = { xcom_qi, xcom_addref, xcom_release, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0 };
    rs->vtbl = rs_vtbl;
    rs->ref_count = 1;
    *ppv = rs;
    return S_OK;
}

static void record_desc_slot(XD3D12_CPU_DESCRIPTOR_HANDLE dest, uint32_t dtype, void* resObj, uint64_t off, uint32_t sz) {
    XDescHeapObj* dh = g_last_desc_heap;
    if (!dh || !resObj) return;
    if (dh->count < 16) {
        uint32_t idx = dh->count++;
        (void)dest;
        dh->entries[idx].desc_type = dtype;
        dh->entries[idx].res_id = ((XResourceObj*)resObj)->res_id;
        dh->entries[idx].offset = off;
        dh->entries[idx].size = sz;
    }
}

static void WINAPI dev_create_cbv(void* self, const UINT64* desc, XD3D12_CPU_DESCRIPTOR_HANDLE dest) {
    (void)self;
    if (!desc) return;
    XDescHeapObj* dh = g_last_desc_heap;
    if (!dh || dh->count >= 16) return;
    uint32_t idx = dh->count++;
    (void)dest;
    dh->entries[idx].desc_type = XMTL_DESC_CBV;
    dh->entries[idx].res_id = desc[0] >> 20;
    dh->entries[idx].offset = 0;
    dh->entries[idx].size = (uint32_t)desc[1];
}

static void WINAPI dev_create_srv(void* self, void* resObj, const void* desc, XD3D12_CPU_DESCRIPTOR_HANDLE dest) {
    (void)self; (void)desc;
    record_desc_slot(dest, XMTL_DESC_SRV, resObj, 0, resObj ? (uint32_t)((XResourceObj*)resObj)->byte_size : 0);
}

static void WINAPI dev_create_uav(void* self, void* resObj, void* counterRes, const void* desc, XD3D12_CPU_DESCRIPTOR_HANDLE dest) {
    (void)self; (void)counterRes; (void)desc;
    record_desc_slot(dest, XMTL_DESC_UAV, resObj, 0, resObj ? (uint32_t)((XResourceObj*)resObj)->byte_size : 0);
}

static void WINAPI dev_create_rtv(void* self, void* resObj, const void* desc, XD3D12_CPU_DESCRIPTOR_HANDLE dest) {
    (void)self; (void)desc;
    (void)resObj;
    (void)dest;
}

static HRESULT WINAPI dev_check_feature(void* self, UINT feature, void* data, UINT size) {
    (void)self; (void)feature;
    if (data && size > 0) memset(data, 0, size);
    /* Report D3D_FEATURE_LEVEL_12_2 (0xC200) / Shader Model 6.6 / Mesh Shaders when queried */
    if (feature == 0 && data && size >= 16) {
        ((UINT*)data)[3] = 0xC200;
    } else if (feature == 7 && data && size >= 4) {
        *(UINT*)data = 0x66; /* D3D_SHADER_MODEL_6_6 */
    }
    return S_OK;
}

static HRESULT WINAPI dev_create_heap(void* self, const void* desc, const void* riid, void** ppv) {
    (void)self; (void)desc; (void)riid;
    XComObj* h = (XComObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XComObj));
    if (!h) return E_OUTOFMEMORY;
    static void* heap_obj_vtbl[8] = { xcom_qi, xcom_addref, xcom_release, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0, stub_hr_0 };
    h->vtbl = heap_obj_vtbl;
    h->ref_count = 1;
    *ppv = h;
    return S_OK;
}

static HRESULT WINAPI dev_create_committed_res(
    void* self, const XD3D12_HEAP_PROPERTIES* props, UINT heapFlags,
    const XD3D12_RESOURCE_DESC* desc, UINT initialState, const void* clearVal,
    const void* riid, void** ppv
) {
    (void)self; (void)props; (void)heapFlags; (void)initialState; (void)clearVal; (void)riid;
    XmtlCreateResourceReq req;
    memset(&req, 0, sizeof(req));
    req.kind = (desc->Dimension == 1) ? XMTL_RES_BUFFER : XMTL_RES_TEXTURE_2D;
    req.format = desc->Format;
    req.width = desc->Width;
    req.height = desc->Height ? desc->Height : 1;
    req.mip_levels = desc->MipLevels ? desc->MipLevels : 1;
    req.usage_flags = desc->Flags;

    uint64_t res_id = 0;
    if (xmtl_rpc_call(OP_CREATE_RESOURCE, &req, sizeof(req), &res_id, sizeof(res_id), NULL) != XMTL_OK) {
        return E_OUTOFMEMORY;
    }
    uint64_t bytes = (req.kind == XMTL_RES_BUFFER) ? req.width : (req.width * req.height * 4);
    XResourceObj* obj = make_resource_obj(res_id, bytes, req.kind);
    if (!obj) return E_OUTOFMEMORY;
    *ppv = obj;
    return S_OK;
}

static HRESULT WINAPI dev_create_placed_res(
    void* self, void* heap, UINT64 heapOffset, const XD3D12_RESOURCE_DESC* desc,
    UINT initialState, const void* clearVal, const void* riid, void** ppv
) {
    (void)heap; (void)heapOffset;
    return dev_create_committed_res(self, NULL, 0, desc, initialState, clearVal, riid, ppv);
}

static HRESULT WINAPI dev_create_fence(void* self, UINT64 initialVal, UINT flags, const void* riid, void** ppv) {
    (void)self; (void)flags; (void)riid;
    uint64_t initv = initialVal;
    uint64_t fid = 0;
    if (xmtl_rpc_call(OP_CREATE_FENCE, &initv, sizeof(initv), &fid, sizeof(fid), NULL) != XMTL_OK) return E_FAIL;
    XFenceObj* f = (XFenceObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XFenceObj));
    if (!f) return E_OUTOFMEMORY;
    f->base.vtbl = g_fence_vtbl;
    f->base.ref_count = 1;
    f->fence_id = fid;
    f->last_value = initialVal;
    *ppv = f;
    return S_OK;
}

/* ---- IDXGISwapChain3 ---- */
static void* g_sc_vtbl[40];

static HRESULT WINAPI sc_present(void* self, UINT syncInterval, UINT flags) {
    (void)syncInterval; (void)flags;
    XSwapChainObj* sc = (XSwapChainObj*)self;
    int32_t st = xmtl_rpc_call(OP_PRESENT, &sc->swapchain_id, sizeof(sc->swapchain_id), NULL, 0, NULL);
    return st == XMTL_OK ? S_OK : E_FAIL;
}

static HRESULT WINAPI sc_get_buffer(void* self, UINT buffer, const void* riid, void** ppv) {
    (void)buffer; (void)riid;
    XSwapChainObj* sc = (XSwapChainObj*)self;
    XResourceObj* r = make_resource_obj(sc->backbuffer_res_id, (uint64_t)sc->width * sc->height * 4, XMTL_RES_TEXTURE_2D);
    if (!r) return E_OUTOFMEMORY;
    *ppv = r;
    return S_OK;
}

static UINT WINAPI sc_get_cur_idx(void* self) { (void)self; return 0; }

/* ---- IDXGIAdapter1 & IDXGIFactory4 ---- */
static void* g_adapter_vtbl[12];
static void* g_factory_vtbl[28];

static HRESULT WINAPI adapter_get_desc1(void* self, XDXGI_ADAPTER_DESC1* desc) {
    if (!desc) return E_POINTER;
    XAdapterObj* a = (XAdapterObj*)self;
    memset(desc, 0, sizeof(*desc));
    MultiByteToWideChar(CP_UTF8, 0, a->info.device_name, -1, desc->Description, 128);
    desc->VendorId = a->info.vendor_id;
    desc->DeviceId = a->info.device_id;
    desc->DedicatedVideoMemory = (SIZE_T)a->info.recommended_vram_budget;
    desc->SharedSystemMemory = (SIZE_T)a->info.unified_memory_bytes;
    return S_OK;
}

static HRESULT WINAPI factory_enum_adapters1(void* self, UINT idx, void** ppAdapter) {
    (void)self;
    if (idx > 0) return 0x887A0002L; /* DXGI_ERROR_NOT_FOUND */
    XAdapterObj* a = (XAdapterObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XAdapterObj));
    if (!a) return E_OUTOFMEMORY;
    a->base.vtbl = g_adapter_vtbl;
    a->base.ref_count = 1;
    xmtl_rpc_call(OP_GET_ADAPTER_INFO, NULL, 0, &a->info, sizeof(a->info), NULL);
    *ppAdapter = a;
    return S_OK;
}

static HRESULT WINAPI factory_create_swapchain_hwnd(
    void* self, void* pDevice, HWND hWnd, const XDXGI_SWAP_CHAIN_DESC1* desc,
    const void* fsDesc, void* restrictOutput, void** ppSwapChain
) {
    (void)self; (void)pDevice; (void)fsDesc; (void)restrictOutput;
    if (!desc || !ppSwapChain) return E_POINTER;
    XmtlCreateSwapchainReq req;
    memset(&req, 0, sizeof(req));
    req.width = desc->Width ? desc->Width : 1280;
    req.height = desc->Height ? desc->Height : 720;
    req.format = desc->Format ? desc->Format : XMTL_FMT_BGRA8_UNORM;
    req.buffer_count = desc->BufferCount ? desc->BufferCount : 2;
    const char* hl = getenv("XMTL_HEADLESS");
    req.headless = (hl && hl[0] == '1') || (hWnd == NULL);
    snprintf(req.title, sizeof(req.title), "Xbox-Metal Layer");

    XmtlCreateSwapchainResp resp;
    memset(&resp, 0, sizeof(resp));
    if (xmtl_rpc_call(OP_CREATE_SWAPCHAIN, &req, sizeof(req), &resp, sizeof(resp), NULL) != XMTL_OK) {
        return E_FAIL;
    }
    XSwapChainObj* sc = (XSwapChainObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XSwapChainObj));
    if (!sc) return E_OUTOFMEMORY;
    sc->base.vtbl = g_sc_vtbl;
    sc->base.ref_count = 1;
    sc->swapchain_id = resp.swapchain_id;
    sc->backbuffer_res_id = resp.backbuffer_res_id;
    sc->width = req.width;
    sc->height = req.height;
    sc->format = req.format;
    *ppSwapChain = sc;
    return S_OK;
}

static void init_vtbls(void) {
    static LONG inited = 0;
    if (InterlockedCompareExchange(&inited, 1, 0) != 0) return;

    for (int i = 0; i < 48; ++i) g_device_vtbl[i] = (void*)stub_hr_0;
    g_device_vtbl[0] = (void*)xcom_qi;
    g_device_vtbl[1] = (void*)xcom_addref;
    g_device_vtbl[2] = (void*)xcom_release;
    g_device_vtbl[7] = (void*)stub_uint_1;
    g_device_vtbl[8] = (void*)dev_create_cmd_queue;
    g_device_vtbl[9] = (void*)dev_create_cmd_alloc;
    g_device_vtbl[10] = (void*)dev_create_gfx_pso;
    g_device_vtbl[11] = (void*)dev_create_compute_pso;
    g_device_vtbl[12] = (void*)dev_create_cmd_list;
    g_device_vtbl[13] = (void*)dev_check_feature;
    g_device_vtbl[14] = (void*)dev_create_desc_heap;
    g_device_vtbl[15] = (void*)dev_get_desc_inc;
    g_device_vtbl[16] = (void*)dev_create_root_sig;
    g_device_vtbl[17] = (void*)dev_create_cbv;
    g_device_vtbl[18] = (void*)dev_create_srv;
    g_device_vtbl[19] = (void*)dev_create_uav;
    g_device_vtbl[20] = (void*)dev_create_rtv;
    g_device_vtbl[27] = (void*)dev_create_committed_res;
    g_device_vtbl[28] = (void*)dev_create_heap;
    g_device_vtbl[29] = (void*)dev_create_placed_res;
    g_device_vtbl[36] = (void*)dev_create_fence;

    for (int i = 0; i < 20; ++i) g_queue_vtbl[i] = (void*)stub_hr_0;
    g_queue_vtbl[0] = (void*)xcom_qi;
    g_queue_vtbl[1] = (void*)xcom_addref;
    g_queue_vtbl[2] = (void*)xcom_release;
    g_queue_vtbl[10] = (void*)cq_execute_lists;
    g_queue_vtbl[14] = (void*)cq_signal;

    for (int i = 0; i < 64; ++i) g_cmdlist_vtbl[i] = (void*)cl_noop;
    g_cmdlist_vtbl[0] = (void*)xcom_qi;
    g_cmdlist_vtbl[1] = (void*)xcom_addref;
    g_cmdlist_vtbl[2] = (void*)xcmd_release;
    g_cmdlist_vtbl[9] = (void*)cl_close;
    g_cmdlist_vtbl[10] = (void*)cl_reset;
    g_cmdlist_vtbl[12] = (void*)cl_draw_instanced;
    g_cmdlist_vtbl[13] = (void*)cl_draw_indexed_instanced;
    g_cmdlist_vtbl[15] = (void*)cl_copy_buffer;
    g_cmdlist_vtbl[32] = (void*)cl_set_gfx_root_desc_table;
    g_cmdlist_vtbl[36] = (void*)cl_set_root_32bit_consts;
    g_cmdlist_vtbl[38] = (void*)cl_set_gfx_root_cbv;
    g_cmdlist_vtbl[45] = (void*)cl_set_viewports;
    g_cmdlist_vtbl[46] = (void*)cl_set_scissors;
    g_cmdlist_vtbl[49] = (void*)cl_set_pso;
    g_cmdlist_vtbl[50] = (void*)cl_set_index_buffer;
    g_cmdlist_vtbl[51] = (void*)cl_set_vertex_buffers;
    g_cmdlist_vtbl[53] = (void*)cl_set_render_targets;
    g_cmdlist_vtbl[55] = (void*)cl_clear_rtv;

    for (int i = 0; i < 16; ++i) g_res_vtbl[i] = (void*)stub_hr_0;
    g_res_vtbl[0] = (void*)xcom_qi;
    g_res_vtbl[1] = (void*)xcom_addref;
    g_res_vtbl[2] = (void*)xres_release;
    g_res_vtbl[8] = (void*)res_map;
    g_res_vtbl[9] = (void*)res_unmap;
    g_res_vtbl[11] = (void*)res_get_gpu_va;

    for (int i = 0; i < 16; ++i) g_fence_vtbl[i] = (void*)stub_hr_0;
    g_fence_vtbl[0] = (void*)xcom_qi;
    g_fence_vtbl[1] = (void*)xcom_addref;
    g_fence_vtbl[2] = (void*)xcom_release;
    g_fence_vtbl[8] = (void*)fence_get_completed;
    g_fence_vtbl[9] = (void*)fence_set_event;
    g_fence_vtbl[10] = (void*)fence_signal;

    for (int i = 0; i < 12; ++i) g_heap_vtbl[i] = (void*)stub_hr_0;
    g_heap_vtbl[0] = (void*)xcom_qi;
    g_heap_vtbl[1] = (void*)xcom_addref;
    g_heap_vtbl[2] = (void*)xcom_release;
    g_heap_vtbl[9] = (void*)heap_cpu_start;
    g_heap_vtbl[10] = (void*)heap_gpu_start;

    for (int i = 0; i < 40; ++i) g_sc_vtbl[i] = (void*)stub_hr_0;
    g_sc_vtbl[0] = (void*)xcom_qi;
    g_sc_vtbl[1] = (void*)xcom_addref;
    g_sc_vtbl[2] = (void*)xcom_release;
    g_sc_vtbl[8] = (void*)sc_present;
    g_sc_vtbl[9] = (void*)sc_get_buffer;
    g_sc_vtbl[36] = (void*)sc_get_cur_idx;

    for (int i = 0; i < 12; ++i) g_adapter_vtbl[i] = (void*)stub_hr_0;
    g_adapter_vtbl[0] = (void*)xcom_qi;
    g_adapter_vtbl[1] = (void*)xcom_addref;
    g_adapter_vtbl[2] = (void*)xcom_release;
    g_adapter_vtbl[10] = (void*)adapter_get_desc1;

    for (int i = 0; i < 28; ++i) g_factory_vtbl[i] = (void*)stub_hr_0;
    g_factory_vtbl[0] = (void*)xcom_qi;
    g_factory_vtbl[1] = (void*)xcom_addref;
    g_factory_vtbl[2] = (void*)xcom_release;
    g_factory_vtbl[7] = (void*)factory_enum_adapters1;
    g_factory_vtbl[12] = (void*)factory_enum_adapters1;
    g_factory_vtbl[15] = (void*)factory_create_swapchain_hwnd;
}

__declspec(dllexport) HRESULT WINAPI D3D12CreateDevice(
    void* pAdapter, UINT MinimumFeatureLevel, const void* riid, void** ppDevice
) {
    (void)pAdapter; (void)MinimumFeatureLevel; (void)riid;
    init_vtbls();
    if (!ppDevice) return E_POINTER;
    if (xmtl_rpc_call(OP_CREATE_DEVICE, NULL, 0, NULL, 0, NULL) != XMTL_OK) {
        return E_FAIL;
    }
    XComObj* dev = (XComObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XComObj));
    if (!dev) return E_OUTOFMEMORY;
    dev->vtbl = g_device_vtbl;
    dev->ref_count = 1;
    *ppDevice = dev;
    return S_OK;
}

__declspec(dllexport) HRESULT WINAPI D3D12CreateDeviceX(
    const void* params, const void* riid, void** ppDevice
) {
    (void)params;
    return D3D12CreateDevice(NULL, 0xC000, riid, ppDevice);
}

__declspec(dllexport) HRESULT WINAPI D3D12GetInterface(const void* rclsid, const void* riid, void** ppvDebug) {
    (void)rclsid; (void)riid; (void)ppvDebug;
    return E_NOINTERFACE;
}

__declspec(dllexport) HRESULT WINAPI D3D12GetDebugInterface(const void* riid, void** ppvDebug) {
    (void)riid; (void)ppvDebug;
    return E_NOINTERFACE;
}

__declspec(dllexport) HRESULT WINAPI D3D12SerializeRootSignature(
    const void* rootSig, UINT version, void** ppBlob, void** ppErrorBlob
) {
    (void)rootSig; (void)version; (void)ppErrorBlob;
    if (ppBlob) *ppBlob = NULL;
    return S_OK;
}

__declspec(dllexport) HRESULT WINAPI CreateDXGIFactory1(const void* riid, void** ppFactory) {
    (void)riid;
    init_vtbls();
    if (!ppFactory) return E_POINTER;
    XComObj* f = (XComObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XComObj));
    if (!f) return E_OUTOFMEMORY;
    f->vtbl = g_factory_vtbl;
    f->ref_count = 1;
    *ppFactory = f;
    return S_OK;
}

__declspec(dllexport) HRESULT WINAPI CreateDXGIFactory2(UINT Flags, const void* riid, void** ppFactory) {
    (void)Flags;
    return CreateDXGIFactory1(riid, ppFactory);
}

/* Helper exported for verification tests reading back rendered pixels from Metal */
__declspec(dllexport) HRESULT WINAPI D3D12SerializeVersionedRootSignature(
    const void* rootSig, void** ppBlob, void** ppErrorBlob
) {
    (void)rootSig; (void)ppErrorBlob;
    if (ppBlob) *ppBlob = NULL;
    return S_OK;
}

__declspec(dllexport) int32_t WINAPI XmtlReadbackResource(void* resObj, uint64_t offset, uint32_t size, void* outBuf) {
    XResourceObj* r = (XResourceObj*)resObj;
    XmtlReadbackReq req;
    req.res_id = r->res_id;
    req.offset = offset;
    req.size = size;
    uint32_t got = 0;
    return xmtl_rpc_call(OP_READBACK_RESOURCE, &req, sizeof(req), outBuf, size, &got);
}

__declspec(dllexport) int32_t WINAPI XmtlUploadTexture(
    void* resObj, uint32_t width, uint32_t height, uint32_t bytesPerRow, const void* pixels
) {
    XResourceObj* r = (XResourceObj*)resObj;
    uint32_t dataSize = bytesPerRow * height;
    uint8_t* pkt = (uint8_t*)HeapAlloc(GetProcessHeap(), 0, sizeof(XmtlUploadTextureReq) + dataSize);
    if (!pkt) return XMTL_ERR_OUT_OF_MEMORY;
    XmtlUploadTextureReq req;
    req.res_id = r->res_id;
    req.width = width;
    req.height = height;
    req.bytes_per_row = bytesPerRow;
    req.mip_level = 0;
    req.data_size = dataSize;
    memcpy(pkt, &req, sizeof(req));
    memcpy(pkt + sizeof(req), pixels, dataSize);
    int32_t st = xmtl_rpc_call(OP_UPLOAD_TEXTURE, pkt, sizeof(req) + dataSize, NULL, 0, NULL);
    HeapFree(GetProcessHeap(), 0, pkt);
    return st;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reason; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) init_vtbls();
    return TRUE;
}
