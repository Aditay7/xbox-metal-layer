#ifndef XMTL_WIN_CLIENT_H
#define XMTL_WIN_CLIENT_H

#include <stdint.h>
#include "../include/xbox_metal_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/// Send a synchronous RPC to the native arm64 xbox-metal-host daemon over 127.0.0.1.
int32_t xmtl_rpc_call(
    uint16_t opcode,
    const void* req_payload,
    uint32_t req_len,
    void* resp_buf,
    uint32_t resp_cap,
    uint32_t* out_resp_len
);

/// Push a packet into the zero-copy shared-memory ring (falls back to TCP if ring full/unattached).
int32_t xmtl_shm_enqueue(uint16_t opcode, const void* payload, uint32_t len);

/// Flush all queued shared-memory ring packets on the native arm64 Metal host.
int32_t xmtl_shm_flush(void);

/// Convert a Wine Z:\... or C:\... path into a macOS Unix path for DirectStorage.
void xmtl_win_path_to_unix(const wchar_t* win_path, char* unix_out, uint32_t cap);

#ifdef __cplusplus
}
#endif

#endif /* XMTL_WIN_CLIENT_H */
