#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void (CALLBACK* XTaskQueueCallback)(void* context, BOOL canceled);

typedef struct XTaskItem {
    XTaskQueueCallback cb;
    void* ctx;
    struct XTaskItem* next;
} XTaskItem;

typedef struct XTaskQueueObject {
    LONG ref_count;
    CRITICAL_SECTION lock;
    HANDLE sem;
    HANDLE worker;
    volatile LONG stopping;
    XTaskItem* head;
    XTaskItem* tail;
} XTaskQueueObject;

typedef struct XUserObject {
    uint64_t xuid;
    char gamertag[32];
} XUserObject;

typedef struct XAsyncBlock {
    void* queue;
    void* context;
    void (CALLBACK* callback)(struct XAsyncBlock* async);
    uint8_t internal[32];
} XAsyncBlock;

static volatile LONG g_gdk_initialized = 0;
static uint32_t g_title_id = 0x584D544Cu; /* 'XMTL' */

static DWORD WINAPI task_worker_proc(LPVOID param) {
    XTaskQueueObject* q = (XTaskQueueObject*)param;
    for (;;) {
        WaitForSingleObject(q->sem, INFINITE);
        EnterCriticalSection(&q->lock);
        XTaskItem* item = q->head;
        if (item) {
            q->head = item->next;
            if (!q->head) q->tail = NULL;
        }
        LONG stop = q->stopping;
        LeaveCriticalSection(&q->lock);

        if (item) {
            item->cb(item->ctx, stop ? TRUE : FALSE);
            HeapFree(GetProcessHeap(), 0, item);
            continue;
        }
        if (stop) break;
    }
    return 0;
}

__declspec(dllexport) HRESULT WINAPI XGameRuntimeInitialize(void) {
    InterlockedExchange(&g_gdk_initialized, 1);
    return S_OK;
}

__declspec(dllexport) void WINAPI XGameRuntimeUninitialize(void) {
    InterlockedExchange(&g_gdk_initialized, 0);
}

__declspec(dllexport) HRESULT WINAPI XGameGetXboxTitleId(uint32_t* titleId) {
    if (!titleId) return E_POINTER;
    *titleId = g_title_id;
    return S_OK;
}

__declspec(dllexport) HRESULT WINAPI XTaskQueueCreate(
    int workMode,
    int completionMode,
    void** queue
) {
    (void)workMode;
    (void)completionMode;
    if (!queue) return E_POINTER;
    XTaskQueueObject* q = (XTaskQueueObject*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XTaskQueueObject));
    if (!q) return E_OUTOFMEMORY;
    q->ref_count = 1;
    InitializeCriticalSection(&q->lock);
    q->sem = CreateSemaphoreW(NULL, 0, 0x7FFFFFFF, NULL);
    q->worker = CreateThread(NULL, 0, task_worker_proc, q, 0, NULL);
    *queue = q;
    return S_OK;
}

__declspec(dllexport) void WINAPI XTaskQueueCloseHandle(void* queue) {
    if (!queue) return;
    XTaskQueueObject* q = (XTaskQueueObject*)queue;
    if (InterlockedDecrement(&q->ref_count) <= 0) {
        InterlockedExchange(&q->stopping, 1);
        ReleaseSemaphore(q->sem, 1, NULL);
        WaitForSingleObject(q->worker, 2000);
        CloseHandle(q->worker);
        CloseHandle(q->sem);
        DeleteCriticalSection(&q->lock);
        HeapFree(GetProcessHeap(), 0, q);
    }
}

__declspec(dllexport) HRESULT WINAPI XTaskQueueSubmitCallback(
    void* queue,
    int port,
    void* callbackContext,
    XTaskQueueCallback callback
) {
    (void)port;
    if (!callback) return E_INVALIDARG;
    if (!queue) {
        callback(callbackContext, FALSE);
        return S_OK;
    }
    XTaskQueueObject* q = (XTaskQueueObject*)queue;
    XTaskItem* item = (XTaskItem*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XTaskItem));
    if (!item) return E_OUTOFMEMORY;
    item->cb = callback;
    item->ctx = callbackContext;
    EnterCriticalSection(&q->lock);
    if (q->tail) q->tail->next = item;
    else q->head = item;
    q->tail = item;
    LeaveCriticalSection(&q->lock);
    ReleaseSemaphore(q->sem, 1, NULL);
    return S_OK;
}

__declspec(dllexport) BOOL WINAPI XTaskQueueDispatch(void* queue, int port, uint32_t timeoutInMs) {
    (void)queue;
    (void)port;
    Sleep(timeoutInMs > 10 ? 10 : timeoutInMs);
    return FALSE;
}

__declspec(dllexport) HRESULT WINAPI XUserAddAsync(uint32_t options, XAsyncBlock* async) {
    (void)options;
    if (!async) return E_INVALIDARG;
    if (async->callback) async->callback(async);
    return S_OK;
}

__declspec(dllexport) HRESULT WINAPI XUserAddResult(XAsyncBlock* async, void** newUser) {
    (void)async;
    if (!newUser) return E_POINTER;
    XUserObject* u = (XUserObject*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XUserObject));
    if (!u) return E_OUTOFMEMORY;
    u->xuid = 0x0009000000000001ull;
    snprintf(u->gamertag, sizeof(u->gamertag), "XboxMetalPlayer");
    *newUser = u;
    return S_OK;
}

__declspec(dllexport) HRESULT WINAPI XUserGetId(void* user, uint64_t* userId) {
    if (!userId) return E_POINTER;
    XUserObject* u = (XUserObject*)user;
    *userId = u ? u->xuid : 0x0009000000000001ull;
    return S_OK;
}

__declspec(dllexport) HRESULT WINAPI XUserGetGamertag(
    void* user, int gamertagComponent, size_t size, char* gamertag, size_t* used
) {
    (void)gamertagComponent;
    XUserObject* u = (XUserObject*)user;
    const char* tag = u ? u->gamertag : "XboxMetalPlayer";
    size_t len = strlen(tag) + 1;
    if (used) *used = len;
    if (!gamertag || size < len) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    memcpy(gamertag, tag, len);
    return S_OK;
}

__declspec(dllexport) void WINAPI XUserCloseHandle(void* user) {
    if (user) HeapFree(GetProcessHeap(), 0, user);
}

__declspec(dllexport) HRESULT WINAPI XPackageGetCurrentProcessPackageIdentifier(
    size_t bufferSize,
    char* buffer
) {
    const char* id = "XboxMetal.Runtime.Package_1.0.0.0_x64";
    if (!buffer || bufferSize <= strlen(id)) return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    strcpy(buffer, id);
    return S_OK;
}

__declspec(dllexport) HRESULT WINAPI XGameSaveInitializeProvider(
    void* user, const char* scid, BOOL syncOnDemand, void** provider
) {
    (void)user; (void)scid; (void)syncOnDemand;
    if (!provider) return E_POINTER;
    *provider = (void*)0x2;
    return S_OK;
}

__declspec(dllexport) void WINAPI XGameSaveCloseProvider(void* provider) {
    (void)provider;
}

__declspec(dllexport) void* WINAPI XMemAlloc(size_t size, uint64_t attributes) {
    (void)attributes;
    return _aligned_malloc(size ? size : 16, 64);
}

__declspec(dllexport) void WINAPI XMemFree(void* address, uint64_t attributes) {
    (void)attributes;
    if (address) _aligned_free(address);
}

/* Xbox physical-to-virtual page aliasing backed by a shared section */
__declspec(dllexport) HANDLE WINAPI XMemCreatePhysicalPages(uint64_t numBytes) {
    if (numBytes == 0) return NULL;
    DWORD hi = (DWORD)(numBytes >> 32);
    DWORD lo = (DWORD)(numBytes & 0xFFFFFFFFu);
    return CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, hi, lo, NULL);
}

__declspec(dllexport) void* WINAPI XMemMapPhysicalPages(
    HANDLE physicalHandle, uint64_t offsetBytes, size_t viewSize, void* desiredBase
) {
    (void)desiredBase;
    if (!physicalHandle) return NULL;
    DWORD hi = (DWORD)(offsetBytes >> 32);
    DWORD lo = (DWORD)(offsetBytes & 0xFFFFFFFFu);
    return MapViewOfFile(physicalHandle, FILE_MAP_ALL_ACCESS, hi, lo, viewSize);
}

__declspec(dllexport) void WINAPI XMemUnmapPhysicalPages(void* baseAddress) {
    if (baseAddress) UnmapViewOfFile(baseAddress);
}

__declspec(dllexport) void WINAPI XMemFreePhysicalPages(HANDLE physicalHandle) {
    if (physicalHandle) CloseHandle(physicalHandle);
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reason; (void)reserved;
    return TRUE;
}
