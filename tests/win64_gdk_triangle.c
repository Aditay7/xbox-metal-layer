#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Imported from xgameruntime.dll */
HRESULT WINAPI XGameRuntimeInitialize(void);
void WINAPI XGameRuntimeUninitialize(void);
HRESULT WINAPI XGameGetXboxTitleId(uint32_t* titleId);
HRESULT WINAPI XPackageGetCurrentProcessPackageIdentifier(size_t bufferSize, char* buffer);
HRESULT WINAPI XTaskQueueCreate(int workMode, int completionMode, void** queue);
void WINAPI XTaskQueueCloseHandle(void* queue);
HRESULT WINAPI XTaskQueueSubmitCallback(void* queue, int port, void* ctx, void (CALLBACK* cb)(void*, BOOL));
void* WINAPI XMemAlloc(size_t size, uint64_t attributes);
void WINAPI XMemFree(void* address, uint64_t attributes);
HANDLE WINAPI XMemCreatePhysicalPages(uint64_t numBytes);
void* WINAPI XMemMapPhysicalPages(HANDLE h, uint64_t offset, size_t viewSize, void* desired);
void WINAPI XMemUnmapPhysicalPages(void* baseAddress);
void WINAPI XMemFreePhysicalPages(HANDLE h);

/* Imported from d3d12_xs.dll */
HRESULT WINAPI CreateDXGIFactory1(const void* riid, void** ppFactory);
HRESULT WINAPI D3D12CreateDeviceX(const void* params, const void* riid, void** ppDevice);
int32_t WINAPI XmtlReadbackResource(void* resObj, uint64_t offset, uint32_t size, void* outBuf);

typedef struct ComAny { void** vtbl; } ComAny;

typedef struct XAdapterDesc1 {
    WCHAR Description[128];
    UINT VendorId, DeviceId, SubSysId, Revision;
    SIZE_T DedicatedVideoMemory, DedicatedSystemMemory, SharedSystemMemory;
    LUID AdapterLuid;
    UINT Flags;
} XAdapterDesc1;

typedef struct XSwapChainDesc1 {
    UINT Width, Height, Format;
    BOOL Stereo;
    UINT SampleCount, SampleQuality;
    UINT BufferUsage, BufferCount, Scaling, SwapEffect, AlphaMode, Flags;
} XSwapChainDesc1;

typedef struct XShaderBytecode { const void* pShaderBytecode; SIZE_T BytecodeLength; } XShaderBytecode;

typedef struct XGfxPsoDesc {
    void* pRootSignature;
    XShaderBytecode VS, PS, DS, HS, GS;
    uint8_t StreamOutput[24];
    uint8_t BlendState[328];
    UINT SampleMask;
    uint8_t RasterizerState[40];
    uint8_t DepthStencilState[56];
    const void* InputLayout[2];
    UINT IBStripCutValue, PrimitiveTopologyType, NumRenderTargets;
    UINT RTVFormats[8];
    UINT DSVFormat;
    UINT SampleCount, SampleQuality, NodeMask;
    XShaderBytecode CachedPSO;
    UINT Flags;
} XGfxPsoDesc;

typedef struct XCpuDescHandle { SIZE_T ptr; } XCpuDescHandle;
typedef struct XGpuDescHandle { UINT64 ptr; } XGpuDescHandle;

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "WIN64 CHECK FAILED line %d: %s\n", __LINE__, #c); return 1; } } while(0)

static void CALLBACK async_set_event_cb(void* ctx, BOOL canceled) {
    (void)canceled;
    SetEvent((HANDLE)ctx);
}

int main(void) {
    printf("[win64-gdk] 1. Initializing Xbox GDK runtime & physical-to-virtual page aliasing...\n");
    CHECK(XGameRuntimeInitialize() == S_OK);

    uint32_t titleId = 0;
    CHECK(XGameGetXboxTitleId(&titleId) == S_OK);
    char pkg[128] = {0};
    CHECK(XPackageGetCurrentProcessPackageIdentifier(sizeof(pkg), pkg) == S_OK);
    void* xmem = XMemAlloc(4096, 0);
    CHECK(xmem != NULL);
    XMemFree(xmem, 0);

    /* Verify two virtual views alias the exact same physical Xbox pages */
    HANDLE phys = XMemCreatePhysicalPages(65536);
    CHECK(phys != NULL);
    volatile uint32_t* aliasA = (volatile uint32_t*)XMemMapPhysicalPages(phys, 0, 4096, NULL);
    volatile uint32_t* aliasB = (volatile uint32_t*)XMemMapPhysicalPages(phys, 0, 4096, NULL);
    CHECK(aliasA != NULL && aliasB != NULL);
    aliasA[0] = 0xCAFEBABEu;
    CHECK(aliasB[0] == 0xCAFEBABEu);
    XMemUnmapPhysicalPages((void*)aliasA);
    XMemUnmapPhysicalPages((void*)aliasB);
    XMemFreePhysicalPages(phys);
    printf("            TitleID=0x%08X | XMem page aliasing verified\n", titleId);

    void* tq = NULL;
    CHECK(XTaskQueueCreate(0, 0, &tq) == S_OK);
    HANDLE tqEv = CreateEventW(NULL, TRUE, FALSE, NULL);
    CHECK(tqEv != NULL);
    CHECK(XTaskQueueSubmitCallback(tq, 0, tqEv, async_set_event_cb) == S_OK);
    CHECK(WaitForSingleObject(tqEv, 2000) == WAIT_OBJECT_0);
    CloseHandle(tqEv);
    XTaskQueueCloseHandle(tq);

    printf("[win64-gdk] 2. Enumerating DXGI Adapter over Metal bridge...\n");
    ComAny* factory = NULL;
    CHECK(CreateDXGIFactory1(NULL, (void**)&factory) == S_OK);
    typedef HRESULT (WINAPI *PfnEnumAdapters1)(void*, UINT, void**);
    ComAny* adapter = NULL;
    CHECK(((PfnEnumAdapters1)factory->vtbl[12])(factory, 0, (void**)&adapter) == S_OK);

    typedef HRESULT (WINAPI *PfnGetDesc1)(void*, XAdapterDesc1*);
    XAdapterDesc1 adesc;
    CHECK(((PfnGetDesc1)adapter->vtbl[10])(adapter, &adesc) == S_OK);
    char gpuName[128] = {0};
    WideCharToMultiByte(CP_UTF8, 0, adesc.Description, -1, gpuName, sizeof(gpuName), NULL, NULL);
    printf("            Adapter: %s | Vendor=0x%04X Budget=%llu MiB\n",
           gpuName, adesc.VendorId, (unsigned long long)(adesc.DedicatedVideoMemory / (1024 * 1024)));

    printf("[win64-gdk] 3. Creating D3D12_XS device, Descriptor Heap, queue & swapchain...\n");
    ComAny* dev = NULL;
    CHECK(D3D12CreateDeviceX(NULL, NULL, (void**)&dev) == S_OK);

    typedef HRESULT (WINAPI *PfnCheckFeat)(void*, UINT, void*, UINT);
    UINT sm[4] = {0};
    CHECK(((PfnCheckFeat)dev->vtbl[13])(dev, 7, sm, sizeof(sm)) == S_OK);
    CHECK(sm[0] == 0x66);

    typedef HRESULT (WINAPI *PfnCreateQueue)(void*, const void*, const void*, void**);
    ComAny* queue = NULL;
    CHECK(((PfnCreateQueue)dev->vtbl[8])(dev, NULL, NULL, (void**)&queue) == S_OK);

    typedef HRESULT (WINAPI *PfnCreateSwapchain)(void*, void*, HWND, const XSwapChainDesc1*, const void*, void*, void**);
    XSwapChainDesc1 scDesc;
    memset(&scDesc, 0, sizeof(scDesc));
    scDesc.Width = 64; scDesc.Height = 64; scDesc.Format = 87;
    scDesc.SampleCount = 1; scDesc.BufferCount = 2;
    ComAny* sc = NULL;
    CHECK(((PfnCreateSwapchain)factory->vtbl[15])(factory, queue, NULL, &scDesc, NULL, NULL, (void**)&sc) == S_OK);

    typedef HRESULT (WINAPI *PfnGetBuffer)(void*, UINT, const void*, void**);
    ComAny* backbuf = NULL;
    CHECK(((PfnGetBuffer)sc->vtbl[9])(sc, 0, NULL, (void**)&backbuf) == S_OK);

    typedef HRESULT (WINAPI *PfnCreateDescHeap)(void*, const void*, const void*, void**);
    ComAny* descHeap = NULL;
    CHECK(((PfnCreateDescHeap)dev->vtbl[14])(dev, NULL, NULL, (void**)&descHeap) == S_OK);
    typedef void (WINAPI *PfnCreateSrv)(void*, void*, const void*, XCpuDescHandle);
    typedef XCpuDescHandle (WINAPI *PfnCpuStart)(void*);
    typedef XGpuDescHandle (WINAPI *PfnGpuStart)(void*);
    XCpuDescHandle cpuStart = ((PfnCpuStart)descHeap->vtbl[9])(descHeap);
    XGpuDescHandle gpuStart = ((PfnGpuStart)descHeap->vtbl[10])(descHeap);
    ((PfnCreateSrv)dev->vtbl[18])(dev, backbuf, NULL, cpuStart);

    printf("[win64-gdk] 4. Compiling shaders & creating Graphics PSO on M4 Metal...\n");
    const char* vs_msl =
        "#include <metal_stdlib>\nusing namespace metal;\n"
        "struct VSOut { float4 pos [[position]]; };\n"
        "vertex VSOut vs_main(uint vid [[vertex_id]]) {\n"
        "  const float2 p[3] = { float2(-1,-1), float2(3,-1), float2(-1,3) };\n"
        "  VSOut o; o.pos = float4(p[vid], 0, 1); return o;\n}\n";
    const char* ps_msl =
        "#include <metal_stdlib>\nusing namespace metal;\n"
        "fragment float4 ps_main() { return float4(0.0, 1.0, 0.0, 1.0); }\n";

    XGfxPsoDesc psoDesc;
    memset(&psoDesc, 0, sizeof(psoDesc));
    psoDesc.VS.pShaderBytecode = vs_msl; psoDesc.VS.BytecodeLength = strlen(vs_msl);
    psoDesc.PS.pShaderBytecode = ps_msl; psoDesc.PS.BytecodeLength = strlen(ps_msl);
    psoDesc.NumRenderTargets = 1; psoDesc.RTVFormats[0] = 87;
    typedef HRESULT (WINAPI *PfnCreateGfxPso)(void*, const XGfxPsoDesc*, const void*, void**);
    ComAny* pso = NULL;
    CHECK(((PfnCreateGfxPso)dev->vtbl[10])(dev, &psoDesc, NULL, (void**)&pso) == S_OK);

    printf("[win64-gdk] 5. Recording D3D12 command list -> SHM ring -> Metal -> pixel readback...\n");
    typedef HRESULT (WINAPI *PfnCreateCmdList)(void*, UINT, UINT, void*, void*, const void*, void**);
    ComAny* cl = NULL;
    CHECK(((PfnCreateCmdList)dev->vtbl[12])(dev, 0, 0, NULL, pso, NULL, (void**)&cl) == S_OK);

    typedef struct ResIdPeek { void** vtbl; LONG ref; uint64_t res_id; } ResIdPeek;
    XCpuDescHandle rtv = { (SIZE_T)((ResIdPeek*)backbuf)->res_id };
    float clearColor[4] = { 0.0f, 0.0f, 0.0f, 1.0f };

    typedef void (WINAPI *PfnClearRtv)(void*, XCpuDescHandle, const float*, UINT, const void*);
    typedef void (WINAPI *PfnSetRootDescTable)(void*, UINT, XGpuDescHandle);
    typedef void (WINAPI *PfnDrawInstanced)(void*, UINT, UINT, UINT, UINT);
    typedef HRESULT (WINAPI *PfnClose)(void*);
    ((PfnClearRtv)cl->vtbl[55])(cl, rtv, clearColor, 0, NULL);
    ((PfnSetRootDescTable)cl->vtbl[32])(cl, 0, gpuStart);
    ((PfnDrawInstanced)cl->vtbl[12])(cl, 3, 1, 0, 0);
    CHECK(((PfnClose)cl->vtbl[9])(cl) == S_OK);

    typedef void (WINAPI *PfnExec)(void*, UINT, void* const*);
    void* lists[1] = { cl };
    ((PfnExec)queue->vtbl[10])(queue, 1, lists);

    typedef HRESULT (WINAPI *PfnPresent)(void*, UINT, UINT);
    CHECK(((PfnPresent)sc->vtbl[8])(sc, 1, 0) == S_OK);

    typedef HRESULT (WINAPI *PfnCreateFence)(void*, UINT64, UINT, const void*, void**);
    typedef HRESULT (WINAPI *PfnSignal)(void*, void*, UINT64);
    typedef HRESULT (WINAPI *PfnSetEvent)(void*, UINT64, HANDLE);
    ComAny* fence = NULL;
    CHECK(((PfnCreateFence)dev->vtbl[36])(dev, 0, 0, NULL, (void**)&fence) == S_OK);
    CHECK(((PfnSignal)queue->vtbl[14])(queue, fence, 7) == S_OK);
    CHECK(((PfnSetEvent)fence->vtbl[9])(fence, 7, NULL) == S_OK);

    uint8_t px[4] = {0};
    CHECK(XmtlReadbackResource(backbuf, 0, 4, px) == 0);
    CHECK(px[0] == 0 && px[1] == 255 && px[2] == 0 && px[3] == 255);
    printf("            Rendered pixel via x86_64 Wine + SHM -> arm64 Metal: BGRA=(%u,%u,%u,%u)\n",
           px[0], px[1], px[2], px[3]);

    XGameRuntimeUninitialize();
    printf("[win64-gdk] END-TO-END v0.3 WINDOWS x86_64 -> SHM -> METAL TEST PASSED!\n");
    return 0;
}
