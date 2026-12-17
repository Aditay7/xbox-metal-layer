#ifndef XBOX_METAL_SHM_H
#define XBOX_METAL_SHM_H

#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XMTL_SHM_MAGIC    0x5853484Du /* 'XSHM' */
#define XMTL_SHM_SIZE     (4u * 1024u * 1024u)
#define XMTL_SHM_HDR_PAD  64u

typedef struct XmtlShmRingHeader {
    uint32_t magic;
    uint32_t capacity;
    uint32_t write_pos;
    uint32_t read_pos;
    uint64_t packets_pushed;
    uint64_t packets_popped;
    uint8_t  reserved[32];
} XmtlShmRingHeader;

typedef struct XmtlShmPacketHeader {
    uint16_t opcode;
    uint16_t flags;
    uint32_t seq_id;
    uint32_t payload_len;
} XmtlShmPacketHeader;

static inline void xmtl_shm_init(void* base, uint32_t total_bytes) {
    XmtlShmRingHeader* hdr = (XmtlShmRingHeader*)base;
    memset(hdr, 0, sizeof(*hdr));
    hdr->capacity = total_bytes - XMTL_SHM_HDR_PAD;
    __atomic_store_n(&hdr->magic, XMTL_SHM_MAGIC, __ATOMIC_RELEASE);
}

static inline uint32_t xmtl_shm_used(uint32_t w, uint32_t r, uint32_t cap) {
    return (w >= r) ? (w - r) : (cap - r + w);
}

static inline void xmtl_ring_write_bytes(uint8_t* ring_buf, uint32_t cap, uint32_t pos, const void* src, uint32_t len) {
    uint32_t first = cap - pos;
    if (first >= len) {
        memcpy(ring_buf + pos, src, len);
    } else {
        memcpy(ring_buf + pos, src, first);
        memcpy(ring_buf, (const uint8_t*)src + first, len - first);
    }
}

static inline void xmtl_ring_read_bytes(const uint8_t* ring_buf, uint32_t cap, uint32_t pos, void* dst, uint32_t len) {
    uint32_t first = cap - pos;
    if (first >= len) {
        memcpy(dst, ring_buf + pos, len);
    } else {
        memcpy(dst, ring_buf + pos, first);
        memcpy((uint8_t*)dst + first, ring_buf, len - first);
    }
}

static inline int xmtl_shm_push(void* base, uint16_t opcode, uint32_t seq_id, const void* payload, uint32_t len) {
    XmtlShmRingHeader* hdr = (XmtlShmRingHeader*)base;
    if (!hdr || __atomic_load_n(&hdr->magic, __ATOMIC_ACQUIRE) != XMTL_SHM_MAGIC) return 0;

    uint32_t cap = hdr->capacity;
    uint32_t needed = (uint32_t)sizeof(XmtlShmPacketHeader) + len;
    if (needed >= cap) return 0;

    uint32_t w = __atomic_load_n(&hdr->write_pos, __ATOMIC_RELAXED);
    uint32_t r = __atomic_load_n(&hdr->read_pos, __ATOMIC_ACQUIRE);
    uint32_t free_space = cap - 1u - xmtl_shm_used(w, r, cap);
    if (free_space < needed) return 0;

    uint8_t* ring = (uint8_t*)base + XMTL_SHM_HDR_PAD;
    XmtlShmPacketHeader pkt;
    pkt.opcode = opcode;
    pkt.flags = 0;
    pkt.seq_id = seq_id;
    pkt.payload_len = len;

    xmtl_ring_write_bytes(ring, cap, w, &pkt, sizeof(pkt));
    w = (w + (uint32_t)sizeof(pkt)) % cap;
    if (len > 0 && payload) {
        xmtl_ring_write_bytes(ring, cap, w, payload, len);
        w = (w + len) % cap;
    }

    __atomic_store_n(&hdr->packets_pushed, hdr->packets_pushed + 1, __ATOMIC_RELAXED);
    __atomic_store_n(&hdr->write_pos, w, __ATOMIC_RELEASE);
    return 1;
}

static inline int xmtl_shm_pop(void* base, XmtlShmPacketHeader* out_pkt, void* out_buf, uint32_t buf_cap) {
    XmtlShmRingHeader* hdr = (XmtlShmRingHeader*)base;
    if (!hdr || __atomic_load_n(&hdr->magic, __ATOMIC_ACQUIRE) != XMTL_SHM_MAGIC) return 0;

    uint32_t cap = hdr->capacity;
    uint32_t r = __atomic_load_n(&hdr->read_pos, __ATOMIC_RELAXED);
    uint32_t w = __atomic_load_n(&hdr->write_pos, __ATOMIC_ACQUIRE);
    if (xmtl_shm_used(w, r, cap) < sizeof(XmtlShmPacketHeader)) return 0;

    const uint8_t* ring = (const uint8_t*)base + XMTL_SHM_HDR_PAD;
    XmtlShmPacketHeader pkt;
    xmtl_ring_read_bytes(ring, cap, r, &pkt, sizeof(pkt));
    if (xmtl_shm_used(w, r, cap) < sizeof(pkt) + pkt.payload_len) return 0;

    r = (r + (uint32_t)sizeof(pkt)) % cap;
    if (pkt.payload_len > 0) {
        if (pkt.payload_len <= buf_cap && out_buf) {
            xmtl_ring_read_bytes(ring, cap, r, out_buf, pkt.payload_len);
        }
        r = (r + pkt.payload_len) % cap;
    }

    __atomic_store_n(&hdr->packets_popped, hdr->packets_popped + 1, __ATOMIC_RELAXED);
    __atomic_store_n(&hdr->read_pos, r, __ATOMIC_RELEASE);
    if (out_pkt) *out_pkt = pkt;
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* XBOX_METAL_SHM_H */
