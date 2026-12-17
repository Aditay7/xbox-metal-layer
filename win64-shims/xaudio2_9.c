#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "xmtl_win_client.h"

typedef struct XAudioComObj {
    void** vtbl;
    LONG ref_count;
} XAudioComObj;

typedef struct XWaveFormatEx {
    WORD  wFormatTag;
    WORD  nChannels;
    DWORD nSamplesPerSec;
    DWORD nAvgBytesPerSec;
    WORD  nBlockAlign;
    WORD  wBitsPerSample;
    WORD  cbSize;
} XWaveFormatEx;

typedef struct XAudio2Buffer {
    UINT32 Flags;
    UINT32 AudioBytes;
    const BYTE* pAudioData;
    UINT32 PlayBegin;
    UINT32 PlayLength;
    UINT32 LoopBegin;
    UINT32 LoopLength;
    UINT32 LoopCount;
    void*  pContext;
} XAudio2Buffer;

typedef struct XSourceVoiceObj {
    XAudioComObj base;
    uint32_t sample_rate;
    uint16_t channels;
    uint16_t bits;
    uint16_t format_tag;
    uint16_t block_align;
} XSourceVoiceObj;

static int clamp_s16(int v) {
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return v;
}

static uint32_t decode_ima_adpcm_mono(const uint8_t* src, uint32_t src_bytes, uint16_t block_align, int16_t* dst, uint32_t max_samples) {
    static const int step_table[89] = {
        7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,73,80,88,97,107,118,
        130,143,157,173,190,209,230,253,279,307,337,371,408,449,494,544,598,658,724,796,876,963,
        1060,1166,1282,1411,1552,1707,1878,2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,
        5894,6484,7132,7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,24623,
        27086,29794,32767
    };
    static const int index_table[16] = { -1,-1,-1,-1,2,4,6,8,-1,-1,-1,-1,2,4,6,8 };

    uint32_t out_n = 0;
    uint32_t pos = 0;
    if (block_align < 4) block_align = src_bytes;
    while (pos + 4 <= src_bytes && out_n < max_samples) {
        uint32_t blk_end = pos + block_align;
        if (blk_end > src_bytes) blk_end = src_bytes;
        int predictor = (int16_t)(src[pos] | (src[pos + 1] << 8));
        int step_idx = src[pos + 2];
        if (step_idx > 88) step_idx = 88;
        pos += 4;
        dst[out_n++] = (int16_t)predictor;
        while (pos < blk_end && out_n < max_samples) {
            uint8_t b = src[pos++];
            for (int nib_i = 0; nib_i < 2 && out_n < max_samples; ++nib_i) {
                int nib = (nib_i == 0) ? (b & 0x0F) : ((b >> 4) & 0x0F);
                int step = step_table[step_idx];
                int diff = step >> 3;
                if (nib & 1) diff += step >> 2;
                if (nib & 2) diff += step >> 1;
                if (nib & 4) diff += step;
                if (nib & 8) predictor -= diff; else predictor += diff;
                predictor = clamp_s16(predictor);
                step_idx += index_table[nib];
                if (step_idx < 0) step_idx = 0;
                if (step_idx > 88) step_idx = 88;
                dst[out_n++] = (int16_t)predictor;
            }
        }
    }
    return out_n;
}

static void* g_xa2_vtbl[16];
static void* g_master_vtbl[20];
static void* g_source_vtbl[28];

static HRESULT WINAPI xa_qi(void* self, const void* riid, void** ppv) {
    (void)riid; *ppv = self;
    InterlockedIncrement(&((XAudioComObj*)self)->ref_count);
    return S_OK;
}
static ULONG WINAPI xa_addref(void* self) { return (ULONG)InterlockedIncrement(&((XAudioComObj*)self)->ref_count); }
static ULONG WINAPI xa_release(void* self) {
    XAudioComObj* o = (XAudioComObj*)self;
    LONG r = InterlockedDecrement(&o->ref_count);
    if (r <= 0) { HeapFree(GetProcessHeap(), 0, o); return 0; }
    return (ULONG)r;
}
static HRESULT WINAPI xa_stub_hr(void* self) { (void)self; return S_OK; }
static void WINAPI xa_stub_void(void* self) { (void)self; }

static HRESULT WINAPI xa_create_source_voice(
    void* self, void** ppSourceVoice, const XWaveFormatEx* pSourceFormat,
    UINT32 Flags, float MaxFrequencyRatio, void* pCallback, void* pSendList, void* pEffectChain
) {
    (void)self; (void)Flags; (void)MaxFrequencyRatio; (void)pCallback; (void)pSendList; (void)pEffectChain;
    if (!ppSourceVoice) return E_POINTER;
    XSourceVoiceObj* sv = (XSourceVoiceObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XSourceVoiceObj));
    if (!sv) return E_OUTOFMEMORY;
    sv->base.vtbl = g_source_vtbl;
    sv->base.ref_count = 1;
    sv->sample_rate = pSourceFormat ? pSourceFormat->nSamplesPerSec : 48000;
    sv->channels = pSourceFormat ? pSourceFormat->nChannels : 2;
    sv->bits = pSourceFormat ? pSourceFormat->wBitsPerSample : 16;
    sv->format_tag = pSourceFormat ? pSourceFormat->wFormatTag : 1;
    sv->block_align = pSourceFormat ? pSourceFormat->nBlockAlign : 0;
    *ppSourceVoice = sv;
    return S_OK;
}

static HRESULT WINAPI xa_create_mastering_voice(
    void* self, void** ppMasteringVoice, UINT32 InputChannels, UINT32 InputSampleRate,
    UINT32 Flags, const WCHAR* szDeviceId, void* pEffectChain, int StreamCategory
) {
    (void)self; (void)InputChannels; (void)InputSampleRate; (void)Flags;
    (void)szDeviceId; (void)pEffectChain; (void)StreamCategory;
    if (!ppMasteringVoice) return E_POINTER;
    XAudioComObj* mv = (XAudioComObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XAudioComObj));
    if (!mv) return E_OUTOFMEMORY;
    mv->vtbl = g_master_vtbl;
    mv->ref_count = 1;
    *ppMasteringVoice = mv;
    return S_OK;
}

static HRESULT WINAPI sv_submit_buffer(void* self, const XAudio2Buffer* pBuffer, void* pBufferWMA) {
    (void)pBufferWMA;
    XSourceVoiceObj* sv = (XSourceVoiceObj*)self;
    if (!pBuffer || !pBuffer->pAudioData || pBuffer->AudioBytes == 0) return S_OK;

    if (sv->format_tag == 0x0011 && sv->channels == 1) {
        uint32_t max_samp = pBuffer->AudioBytes * 2 + 16;
        int16_t* pcm = (int16_t*)HeapAlloc(GetProcessHeap(), 0, max_samp * sizeof(int16_t));
        if (!pcm) return E_OUTOFMEMORY;
        uint32_t decoded = decode_ima_adpcm_mono(pBuffer->pAudioData, pBuffer->AudioBytes, sv->block_align, pcm, max_samp);
        uint32_t pcm_bytes = decoded * sizeof(int16_t);
        uint32_t total = sizeof(XmtlAudioPcmReq) + pcm_bytes;
        uint8_t* pkt = (uint8_t*)HeapAlloc(GetProcessHeap(), 0, total);
        if (!pkt) { HeapFree(GetProcessHeap(), 0, pcm); return E_OUTOFMEMORY; }
        XmtlAudioPcmReq req = { sv->sample_rate, 1, 16, pcm_bytes };
        memcpy(pkt, &req, sizeof(req));
        memcpy(pkt + sizeof(req), pcm, pcm_bytes);
        xmtl_rpc_call(OP_AUDIO_SUBMIT_PCM, pkt, total, NULL, 0, NULL);
        HeapFree(GetProcessHeap(), 0, pkt);
        HeapFree(GetProcessHeap(), 0, pcm);
        return S_OK;
    }

    uint32_t total = sizeof(XmtlAudioPcmReq) + pBuffer->AudioBytes;
    uint8_t* pkt = (uint8_t*)HeapAlloc(GetProcessHeap(), 0, total);
    if (!pkt) return E_OUTOFMEMORY;
    XmtlAudioPcmReq req;
    req.sample_rate = sv->sample_rate;
    req.channels = sv->channels;
    req.bits_per_sample = sv->bits;
    req.data_size = pBuffer->AudioBytes;
    memcpy(pkt, &req, sizeof(req));
    memcpy(pkt + sizeof(req), pBuffer->pAudioData, pBuffer->AudioBytes);
    xmtl_rpc_call(OP_AUDIO_SUBMIT_PCM, pkt, total, NULL, 0, NULL);
    HeapFree(GetProcessHeap(), 0, pkt);
    return S_OK;
}

static void init_xa_vtbls(void) {
    static LONG inited = 0;
    if (InterlockedCompareExchange(&inited, 1, 0) != 0) return;
    for (int i = 0; i < 16; ++i) g_xa2_vtbl[i] = (void*)xa_stub_hr;
    g_xa2_vtbl[0] = (void*)xa_qi;
    g_xa2_vtbl[1] = (void*)xa_addref;
    g_xa2_vtbl[2] = (void*)xa_release;
    g_xa2_vtbl[5] = (void*)xa_create_source_voice;
    g_xa2_vtbl[7] = (void*)xa_create_mastering_voice;

    for (int i = 0; i < 20; ++i) g_master_vtbl[i] = (void*)xa_stub_hr;
    g_master_vtbl[18] = (void*)xa_stub_void;

    for (int i = 0; i < 28; ++i) g_source_vtbl[i] = (void*)xa_stub_hr;
    g_source_vtbl[18] = (void*)xa_stub_void;
    g_source_vtbl[21] = (void*)sv_submit_buffer;
}

__declspec(dllexport) HRESULT WINAPI XAudio2Create(void** ppXAudio2, UINT32 Flags, UINT32 XAudio2Processor) {
    (void)Flags; (void)XAudio2Processor;
    init_xa_vtbls();
    if (!ppXAudio2) return E_POINTER;
    XAudioComObj* xa = (XAudioComObj*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(XAudioComObj));
    if (!xa) return E_OUTOFMEMORY;
    xa->vtbl = g_xa2_vtbl;
    xa->ref_count = 1;
    *ppXAudio2 = xa;
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)inst; (void)reason; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) init_xa_vtbls();
    return TRUE;
}
