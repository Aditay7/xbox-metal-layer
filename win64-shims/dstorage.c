#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>

#include "xmtl_win_client.h"

typedef struct XDsComObj {
    void** vtbl;
    LONG ref_count;
} XDsComObj;

typedef struct XDsFileObj {
    XDsComObj base;
    char unix_path[512];
} XDsFileObj;

typedef struct XDSTORAGE_REQUEST {
    uint64_t Options;
    const void* SourceFile;
    uint64_t SourceOffset;
    uint32_t SourceSize;
    void* Destination;
    uint64_t DestinationOffset;
    uint32_t UncompressedSize;
    uint64_t CancellationTag;
    const char* Name;
} XDSTORAGE_REQUEST;

static HRESULT WINAPI ds_qi(void* self, const void* riid, void** ppv) {
    (void)riid;
    *ppv = self;
    InterlockedIncrement(&((XDsComObj*)self)->ref_count);
    return S_OK;
}
static ULONG WINAPI ds_addref(void* self) { return (ULONG)InterlockedIncrement(&((XDsComObj*)self)->ref_count); }
static ULONG WINAPI ds_release(void* self) {
    XDsComObj* o = (XDsComObj*)self;
    LONG n = InterlockedDecrement(&o->ref_count);
    if (n <= 0) { HeapFree(GetProcessHeap(), 0, o); return 0; }
    return (ULONG)n;
}

static void* g_ds_factory_vtbl[10];
static void* g_ds_queue_vtbl[16];
static void* g_ds_file_vtbl[6];

static HRESULT WINAPI ds_open_file(void* self, const WCHAR* path, const void* riid, void** ppv) {
    (void)self; (void)riid;
    XDsFileObj* f = (XDsFileObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XDsFileObj));
    if (!f) return E_OUTOFMEMORY;
    f->base.vtbl = g_ds_file_vtbl;
    f->base.ref_count = 1;
    xmtl_win_path_to_unix(path, f->unix_path, sizeof(f->unix_path));
    *ppv = f;
    return S_OK;
}

static HRESULT WINAPI ds_create_queue(void* self, const void* desc, const void* riid, void** ppv) {
    (void)self; (void)desc; (void)riid;
    XDsComObj* q = (XDsComObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XDsComObj));
    if (!q) return E_OUTOFMEMORY;
    q->vtbl = g_ds_queue_vtbl;
    q->ref_count = 1;
    *ppv = q;
    return S_OK;
}

/* Note: passes Xmtl resource ID via Destination field in custom/D3D12 resource struct */
typedef struct XResPeek {
    void** vtbl;
    LONG ref_count;
    uint64_t res_id;
} XResPeek;

static void WINAPI ds_enqueue_request(void* self, const XDSTORAGE_REQUEST* req) {
    (void)self;
    if (!req || !req->SourceFile || !req->Destination) return;
    const XDsFileObj* f = (const XDsFileObj*)req->SourceFile;
    const XResPeek* r = (const XResPeek*)req->Destination;

    XmtlDStorageReadReq rpc;
    memset(&rpc, 0, sizeof(rpc));
    rpc.dst_res_id = r->res_id;
    rpc.dst_offset = req->DestinationOffset;
    rpc.file_offset = req->SourceOffset;
    rpc.size = req->SourceSize;
    strncpy(rpc.unix_path, f->unix_path, sizeof(rpc.unix_path) - 1);
    xmtl_rpc_call(OP_DSTORAGE_READ, &rpc, sizeof(rpc), NULL, 0, NULL);
}

static void WINAPI ds_submit(void* self) { (void)self; }

static HRESULT WINAPI ds_stub_hr(void* self) { (void)self; return S_OK; }

static void init_ds_vtbls(void) {
    static LONG inited = 0;
    if (InterlockedCompareExchange(&inited, 1, 0) != 0) return;
    for (int i = 0; i < 10; ++i) g_ds_factory_vtbl[i] = (void*)ds_stub_hr;
    g_ds_factory_vtbl[0] = (void*)ds_qi;
    g_ds_factory_vtbl[1] = (void*)ds_addref;
    g_ds_factory_vtbl[2] = (void*)ds_release;
    g_ds_factory_vtbl[3] = (void*)ds_create_queue;
    g_ds_factory_vtbl[4] = (void*)ds_open_file;

    for (int i = 0; i < 16; ++i) g_ds_queue_vtbl[i] = (void*)ds_stub_hr;
    g_ds_queue_vtbl[0] = (void*)ds_qi;
    g_ds_queue_vtbl[1] = (void*)ds_addref;
    g_ds_queue_vtbl[2] = (void*)ds_release;
    g_ds_queue_vtbl[3] = (void*)ds_enqueue_request;
    g_ds_queue_vtbl[6] = (void*)ds_submit;

    for (int i = 0; i < 6; ++i) g_ds_file_vtbl[i] = (void*)ds_stub_hr;
    g_ds_file_vtbl[0] = (void*)ds_qi;
    g_ds_file_vtbl[1] = (void*)ds_addref;
    g_ds_file_vtbl[2] = (void*)ds_release;
}

__declspec(dllexport) HRESULT WINAPI DStorageGetFactory(const void* riid, void** ppv) {
    (void)riid;
    init_ds_vtbls();
    if (!ppv) return E_POINTER;
    XDsComObj* f = (XDsComObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XDsComObj));
    if (!f) return E_OUTOFMEMORY;
    f->vtbl = g_ds_factory_vtbl;
    f->ref_count = 1;
    *ppv = f;
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reason; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) init_ds_vtbls();
    return TRUE;
}
