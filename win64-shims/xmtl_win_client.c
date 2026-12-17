#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "xmtl_win_client.h"
#include "../include/xbox_metal_shm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static CRITICAL_SECTION g_rpc_lock;
static LONG g_lock_init = 0;
static SOCKET g_sock = INVALID_SOCKET;
static uint32_t g_seq = 1;

static void* g_shm_view = NULL;
static HANDLE g_shm_file = INVALID_HANDLE_VALUE;
static HANDLE g_shm_map = NULL;
static int g_shm_attempted = 0;

static void ensure_lock(void) {
    if (InterlockedCompareExchange(&g_lock_init, 1, 0) == 0) {
        InitializeCriticalSection(&g_rpc_lock);
    }
}

static int ensure_connected(void) {
    if (g_sock != INVALID_SOCKET) return 1;

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return 0;

    uint16_t port = XMTL_DEFAULT_PORT;
    const char* env_port = getenv("XMTL_HOST_PORT");
    if (env_port && env_port[0]) {
        port = (uint16_t)atoi(env_port);
    }

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return 0;

    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(s, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        closesocket(s);
        return 0;
    }
    g_sock = s;
    return 1;
}

static int send_all(SOCKET s, const uint8_t* p, uint32_t n) {
    uint32_t sent = 0;
    while (sent < n) {
        int r = send(s, (const char*)(p + sent), (int)(n - sent), 0);
        if (r <= 0) return 0;
        sent += (uint32_t)r;
    }
    return 1;
}

static int recv_all(SOCKET s, uint8_t* p, uint32_t n) {
    uint32_t got = 0;
    while (got < n) {
        int r = recv(s, (char*)(p + got), (int)(n - got), 0);
        if (r <= 0) return 0;
        got += (uint32_t)r;
    }
    return 1;
}

static int32_t rpc_locked(
    uint16_t opcode,
    const void* req_payload,
    uint32_t req_len,
    void* resp_buf,
    uint32_t resp_cap,
    uint32_t* out_resp_len
) {
    if (!ensure_connected()) return XMTL_ERR_IO;

    XmtlMsgHeader req;
    memset(&req, 0, sizeof(req));
    req.magic = XMTL_MAGIC;
    req.version = XMTL_PROTOCOL_VER;
    req.opcode = opcode;
    req.seq_id = g_seq++;
    req.payload_len = req_len;

    if (!send_all(g_sock, (const uint8_t*)&req, sizeof(req)) ||
        (req_len > 0 && req_payload && !send_all(g_sock, (const uint8_t*)req_payload, req_len))) {
        closesocket(g_sock);
        g_sock = INVALID_SOCKET;
        return XMTL_ERR_IO;
    }

    XmtlMsgHeader resp;
    if (!recv_all(g_sock, (uint8_t*)&resp, sizeof(resp)) || resp.magic != XMTL_MAGIC) {
        closesocket(g_sock);
        g_sock = INVALID_SOCKET;
        return XMTL_ERR_IO;
    }

    if (resp.payload_len > 0) {
        uint32_t copy_len = resp.payload_len < resp_cap ? resp.payload_len : resp_cap;
        if (copy_len > 0 && resp_buf) {
            if (!recv_all(g_sock, (uint8_t*)resp_buf, copy_len)) {
                closesocket(g_sock);
                g_sock = INVALID_SOCKET;
                return XMTL_ERR_IO;
            }
        }
        uint32_t rem = resp.payload_len - copy_len;
        uint8_t trash[256];
        while (rem > 0) {
            uint32_t chunk = rem > sizeof(trash) ? (uint32_t)sizeof(trash) : rem;
            if (!recv_all(g_sock, trash, chunk)) {
                closesocket(g_sock);
                g_sock = INVALID_SOCKET;
                return XMTL_ERR_IO;
            }
            rem -= chunk;
        }
        if (out_resp_len) *out_resp_len = copy_len;
    } else if (out_resp_len) {
        *out_resp_len = 0;
    }
    return resp.status;
}

static void ensure_shm_attached(void) {
    if (g_shm_view || g_shm_attempted) return;
    g_shm_attempted = 1;

    char winPath[256];
    char unixPath[256];
    DWORD pid = GetCurrentProcessId();
    snprintf(winPath, sizeof(winPath), "Z:\\tmp\\xmtl_ring_%lu.shm", (unsigned long)pid);
    snprintf(unixPath, sizeof(unixPath), "/tmp/xmtl_ring_%lu.shm", (unsigned long)pid);

    HANDLE hf = CreateFileA(winPath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return;

    LARGE_INTEGER sz;
    sz.QuadPart = XMTL_SHM_SIZE;
    if (!SetFilePointerEx(hf, sz, NULL, FILE_BEGIN) || !SetEndOfFile(hf)) {
        CloseHandle(hf);
        return;
    }

    HANDLE hm = CreateFileMappingA(hf, NULL, PAGE_READWRITE, 0, XMTL_SHM_SIZE, NULL);
    if (!hm) {
        CloseHandle(hf);
        return;
    }

    void* view = MapViewOfFile(hm, FILE_MAP_ALL_ACCESS, 0, 0, XMTL_SHM_SIZE);
    if (!view) {
        CloseHandle(hm);
        CloseHandle(hf);
        return;
    }

    xmtl_shm_init(view, XMTL_SHM_SIZE);

    XmtlAttachShmReq req;
    memset(&req, 0, sizeof(req));
    snprintf(req.unix_path, sizeof(req.unix_path), "%s", unixPath);
    req.size = XMTL_SHM_SIZE;
    if (rpc_locked(OP_ATTACH_SHM, &req, sizeof(req), NULL, 0, NULL) != XMTL_OK) {
        UnmapViewOfFile(view);
        CloseHandle(hm);
        CloseHandle(hf);
        return;
    }

    g_shm_file = hf;
    g_shm_map = hm;
    g_shm_view = view;
}

int32_t xmtl_rpc_call(
    uint16_t opcode,
    const void* req_payload,
    uint32_t req_len,
    void* resp_buf,
    uint32_t resp_cap,
    uint32_t* out_resp_len
) {
    ensure_lock();
    EnterCriticalSection(&g_rpc_lock);
    int32_t st = rpc_locked(opcode, req_payload, req_len, resp_buf, resp_cap, out_resp_len);
    LeaveCriticalSection(&g_rpc_lock);
    return st;
}

int32_t xmtl_shm_enqueue(uint16_t opcode, const void* payload, uint32_t len) {
    ensure_lock();
    EnterCriticalSection(&g_rpc_lock);
    ensure_shm_attached();
    if (g_shm_view && xmtl_shm_push(g_shm_view, opcode, g_seq++, payload, len)) {
        LeaveCriticalSection(&g_rpc_lock);
        return XMTL_OK;
    }
    int32_t st = rpc_locked(opcode, payload, len, NULL, 0, NULL);
    LeaveCriticalSection(&g_rpc_lock);
    return st;
}

int32_t xmtl_shm_flush(void) {
    ensure_lock();
    EnterCriticalSection(&g_rpc_lock);
    if (!g_shm_view) {
        LeaveCriticalSection(&g_rpc_lock);
        return XMTL_OK;
    }
    uint32_t count = 0;
    int32_t st = rpc_locked(OP_DRAIN_SHM, NULL, 0, &count, sizeof(count), NULL);
    LeaveCriticalSection(&g_rpc_lock);
    return st;
}

void xmtl_win_path_to_unix(const wchar_t* win_path, char* unix_out, uint32_t cap) {
    if (!win_path || !unix_out || cap == 0) return;
    char tmp[512];
    int n = WideCharToMultiByte(CP_UTF8, 0, win_path, -1, tmp, sizeof(tmp), NULL, NULL);
    if (n <= 0) {
        unix_out[0] = '\0';
        return;
    }
    const char* p = tmp;
    if ((p[0] == 'Z' || p[0] == 'z') && p[1] == ':') {
        p += 2;
    }
    uint32_t i = 0;
    while (*p && i + 1 < cap) {
        unix_out[i++] = (*p == '\\') ? '/' : *p;
        p++;
    }
    unix_out[i] = '\0';
}
