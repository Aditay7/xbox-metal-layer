#import <AppKit/AppKit.h>
#import <AudioToolbox/AudioToolbox.h>
#import <Foundation/Foundation.h>
#import <GameController/GameController.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <QuartzCore/CAMetalLayer.h>

#include <compression.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "metal_backend.h"
#include "../include/xbox_metal_shm.h"
#include "../shader-bridge/shader_bridge.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace xmtl {

namespace {

MTLPixelFormat to_metal_pixel_format(uint32_t fmt) {
    switch (fmt) {
        case XMTL_FMT_RGBA8_UNORM:  return MTLPixelFormatRGBA8Unorm;
        case XMTL_FMT_BGRA8_UNORM:  return MTLPixelFormatBGRA8Unorm;
        case XMTL_FMT_RGBA16_FLOAT: return MTLPixelFormatRGBA16Float;
        case XMTL_FMT_R32_FLOAT:    return MTLPixelFormatR32Float;
        case XMTL_FMT_D32_FLOAT:    return MTLPixelFormatDepth32Float;
        default:                    return MTLPixelFormatBGRA8Unorm;
    }
}

uint64_t bytes_per_pixel(MTLPixelFormat fmt) {
    switch (fmt) {
        case MTLPixelFormatRGBA16Float: return 8;
        case MTLPixelFormatRGBA8Unorm:
        case MTLPixelFormatBGRA8Unorm:
        case MTLPixelFormatR32Float:
        case MTLPixelFormatDepth32Float: return 4;
        default: return 4;
    }
}

struct ResourceEntry {
    uint32_t kind = XMTL_RES_BUFFER;
    uint64_t byte_size = 0;
    uint64_t last_used_seq = 0;
    bool evictable = false;
    id<MTLBuffer> buffer = nil;
    id<MTLTexture> texture = nil;
};

struct SwapchainEntry {
    uint32_t width = 0;
    uint32_t height = 0;
    MTLPixelFormat format = MTLPixelFormatBGRA8Unorm;
    bool headless = true;
    uint64_t backbuffer_res_id = 0;
    NSWindow* window = nil;
    CAMetalLayer* layer = nil;
};

struct ShaderEntry {
    XmtlShaderStage stage = XMTL_STAGE_VERTEX;
    id<MTLLibrary> library = nil;
    id<MTLFunction> function = nil;
};

struct PsoEntry {
    bool is_compute = false;
    id<MTLRenderPipelineState> render_pso = nil;
    id<MTLComputePipelineState> compute_pso = nil;
    id<MTLDepthStencilState> depth_state = nil;
};

struct FenceEntry {
    id<MTLSharedEvent> event = nil;
    MTLSharedEventListener* listener = nil;
};

struct DescriptorTableEntry {
    uint32_t count = 0;
    XmtlDescriptorEntry entries[16]{};
    id<MTLBuffer> arg_buffer = nil;
};

struct BlasEntry {
    id<MTLAccelerationStructure> blas = nil;
};

} // namespace

struct MetalBackend::Impl {
    std::mutex mu;
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> cmd_queue = nil;
    id<MTLIOCommandQueue> io_queue = nil;
    id<MTLSamplerState> sampler_nearest = nil;
    id<MTLSamplerState> sampler_linear = nil;
    dispatch_queue_t event_dispatch_q = nullptr;

    XmtlAdapterInfo info{};
    uint64_t lru_clock = 1;
    uint64_t lru_evictions_count = 0;
    uint64_t lru_bytes_evicted = 0;
    uint64_t next_id = 1;

    std::unordered_map<uint64_t, ResourceEntry> resources;
    std::unordered_map<uint64_t, SwapchainEntry> swapchains;
    std::unordered_map<uint64_t, ShaderEntry> shaders;
    std::unordered_map<uint64_t, PsoEntry> psos;
    std::unordered_map<uint64_t, FenceEntry> fences;
    std::unordered_map<uint64_t, DescriptorTableEntry> desc_tables;
    std::unordered_map<uint64_t, BlasEntry> blas_map;

    void* shm_ptr = nullptr;
    size_t shm_size = 0;

    AudioQueueRef audio_queue = nullptr;
    uint32_t audio_sample_rate = 0;
    uint16_t audio_channels = 0;

    bool ensure_vram_budget(uint64_t needed_bytes) {
        while (info.current_vram_used + needed_bytes > info.recommended_vram_budget) {
            uint64_t victim_id = 0;
            uint64_t oldest_seq = UINT64_MAX;
            for (const auto& kv : resources) {
                if (kv.second.evictable && kv.second.last_used_seq < oldest_seq) {
                    oldest_seq = kv.second.last_used_seq;
                    victim_id = kv.first;
                }
            }
            if (victim_id == 0) {
                return false;
            }
            auto it = resources.find(victim_id);
            uint64_t sz = it->second.byte_size;
            info.current_vram_used = (info.current_vram_used >= sz) ? (info.current_vram_used - sz) : 0;
            lru_evictions_count++;
            lru_bytes_evicted += sz;
            resources.erase(it);
        }
        return true;
    }

    void detach_shm() {
        if (shm_ptr && shm_ptr != MAP_FAILED) {
            ::munmap(shm_ptr, shm_size);
        }
        shm_ptr = nullptr;
        shm_size = 0;
    }
};

MetalBackend::MetalBackend() : impl_(new Impl()) {}

MetalBackend::~MetalBackend() {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->detach_shm();
        if (impl_->audio_queue) {
            AudioQueueStop(impl_->audio_queue, true);
            AudioQueueDispose(impl_->audio_queue, true);
            impl_->audio_queue = nullptr;
        }
        for (auto& kv : impl_->swapchains) {
            if (kv.second.window) {
                NSWindow* w = kv.second.window;
                if ([NSThread isMainThread]) {
                    [w close];
                } else {
                    dispatch_sync(dispatch_get_main_queue(), ^{ [w close]; });
                }
            }
        }
        impl_->blas_map.clear();
        impl_->desc_tables.clear();
        impl_->swapchains.clear();
        impl_->psos.clear();
        impl_->shaders.clear();
        impl_->resources.clear();
        impl_->fences.clear();
        impl_->sampler_nearest = nil;
        impl_->sampler_linear = nil;
        impl_->io_queue = nil;
        impl_->cmd_queue = nil;
        impl_->device = nil;
    }
    delete impl_;
}

bool MetalBackend::initialize(uint64_t override_budget_mb) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->device = MTLCreateSystemDefaultDevice();
        if (!impl_->device) {
            return false;
        }

        impl_->cmd_queue = [impl_->device newCommandQueue];
        if (!impl_->cmd_queue) {
            return false;
        }

        impl_->event_dispatch_q = dispatch_queue_create("com.xmtl.fence.events", DISPATCH_QUEUE_CONCURRENT);

        MTLSamplerDescriptor* sNear = [[MTLSamplerDescriptor alloc] init];
        sNear.minFilter = MTLSamplerMinMagFilterNearest;
        sNear.magFilter = MTLSamplerMinMagFilterNearest;
        impl_->sampler_nearest = [impl_->device newSamplerStateWithDescriptor:sNear];

        MTLSamplerDescriptor* sLin = [[MTLSamplerDescriptor alloc] init];
        sLin.minFilter = MTLSamplerMinMagFilterLinear;
        sLin.magFilter = MTLSamplerMinMagFilterLinear;
        sLin.mipFilter = MTLSamplerMipFilterLinear;
        impl_->sampler_linear = [impl_->device newSamplerStateWithDescriptor:sLin];

        if (@available(macOS 13.0, *)) {
            MTLIOCommandQueueDescriptor* ioDesc = [[MTLIOCommandQueueDescriptor alloc] init];
            ioDesc.type = MTLIOCommandQueueTypeConcurrent;
            ioDesc.priority = MTLIOPriorityHigh;
            NSError* ioErr = nil;
            impl_->io_queue = [impl_->device newIOCommandQueueWithDescriptor:ioDesc error:&ioErr];
        }

        std::memset(&impl_->info, 0, sizeof(impl_->info));
        const char* name = [impl_->device.name UTF8String];
        if (name) {
            std::strncpy(impl_->info.device_name, name, sizeof(impl_->info.device_name) - 1);
        }

        uint64_t phys_mem = [[NSProcessInfo processInfo] physicalMemory];
        uint64_t rec_vram = [impl_->device recommendedMaxWorkingSetSize];
        if (override_budget_mb > 0) {
            rec_vram = std::min(rec_vram, override_budget_mb * 1024ull * 1024ull);
        }

        impl_->info.unified_memory_bytes = phys_mem;
        impl_->info.recommended_vram_budget = rec_vram;
        impl_->info.current_vram_used = 0;
        impl_->info.gpu_core_count = 10;
        impl_->info.vendor_id = 0x106B;
        impl_->info.device_id = 0x0004;
        impl_->info.supports_raytracing = [impl_->device supportsRaytracing] ? 1u : 0u;
        impl_->info.supports_fast_io = (impl_->io_queue != nil) ? 1u : 0u;
        if (@available(macOS 13.0, *)) {
            impl_->info.supports_metalfx = [MTLFXSpatialScalerDescriptor supportsDevice:impl_->device] ? 1u : 0u;
        }

        uint32_t metal_ver = 3;
#ifdef MTLGPUFamilyMetal4
        if ([impl_->device supportsFamily:MTLGPUFamilyMetal4]) {
            metal_ver = 4;
        }
#endif
        impl_->info.metal_major_version = metal_ver;
        impl_->info.supports_mesh_shaders = [impl_->device supportsFamily:MTLGPUFamilyApple7] ? 1u : 0u;
        return true;
    }
}

XmtlAdapterInfo MetalBackend::adapter_info() const {
    std::lock_guard<std::mutex> lock(impl_->mu);
    return impl_->info;
}

XmtlMemoryStats MetalBackend::memory_stats() const {
    std::lock_guard<std::mutex> lock(impl_->mu);
    XmtlMemoryStats s{};
    s.vram_budget = impl_->info.recommended_vram_budget;
    s.vram_used = impl_->info.current_vram_used;
    s.live_resource_count = impl_->resources.size();
    s.lru_evictions_count = impl_->lru_evictions_count;
    s.lru_bytes_evicted = impl_->lru_bytes_evicted;
    return s;
}

XmtlStatus MetalBackend::create_resource(const XmtlCreateResourceReq& req, uint64_t& out_res_id) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (!impl_->device) return XMTL_ERR_INTERNAL;

        ResourceEntry entry;
        entry.kind = req.kind;
        entry.evictable = (req.usage_flags & XMTL_RES_FLAG_EVICTABLE) != 0;
        entry.last_used_seq = impl_->lru_clock++;

        if (req.kind == XMTL_RES_BUFFER) {
            uint64_t size = std::max<uint64_t>(req.width, 256);
            if (!impl_->ensure_vram_budget(size)) {
                return XMTL_ERR_OUT_OF_MEMORY;
            }
            id<MTLBuffer> buf = [impl_->device newBufferWithLength:size options:MTLResourceStorageModeShared];
            if (!buf) return XMTL_ERR_OUT_OF_MEMORY;
            entry.buffer = buf;
            entry.byte_size = size;
        } else if (req.kind == XMTL_RES_TEXTURE_2D) {
            if (req.width == 0 || req.height == 0) return XMTL_ERR_INVALID_ARG;
            MTLPixelFormat fmt = to_metal_pixel_format(req.format);
            uint64_t est_size = req.width * req.height * bytes_per_pixel(fmt);
            if (!impl_->ensure_vram_budget(est_size)) {
                return XMTL_ERR_OUT_OF_MEMORY;
            }

            MTLTextureDescriptor* desc = [MTLTextureDescriptor
                texture2DDescriptorWithPixelFormat:fmt
                                             width:static_cast<NSUInteger>(req.width)
                                            height:static_cast<NSUInteger>(req.height)
                                         mipmapped:(req.mip_levels > 1)];
            if (fmt == MTLPixelFormatDepth32Float || (req.usage_flags & XMTL_RES_FLAG_DEPTH)) {
                desc.storageMode = MTLStorageModePrivate;
                desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
            } else {
                desc.storageMode = MTLStorageModeShared;
                desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget | MTLTextureUsageShaderWrite;
            }
            id<MTLTexture> tex = [impl_->device newTextureWithDescriptor:desc];
            if (!tex) return XMTL_ERR_OUT_OF_MEMORY;
            entry.texture = tex;
            entry.byte_size = est_size;
        } else {
            return XMTL_ERR_INVALID_ARG;
        }

        impl_->info.current_vram_used += entry.byte_size;
        out_res_id = impl_->next_id++;
        impl_->resources[out_res_id] = std::move(entry);
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::destroy_resource(uint64_t res_id) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        auto it = impl_->resources.find(res_id);
        if (it == impl_->resources.end()) return XMTL_ERR_NOT_FOUND;
        uint64_t sz = it->second.byte_size;
        impl_->info.current_vram_used = (impl_->info.current_vram_used >= sz) ? (impl_->info.current_vram_used - sz) : 0;
        impl_->resources.erase(it);
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::touch_resource(uint64_t res_id) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    auto it = impl_->resources.find(res_id);
    if (it == impl_->resources.end()) return XMTL_ERR_NOT_FOUND;
    it->second.last_used_seq = impl_->lru_clock++;
    return XMTL_OK;
}

XmtlStatus MetalBackend::upload_buffer(uint64_t res_id, uint64_t offset, const void* data, uint32_t size) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        auto it = impl_->resources.find(res_id);
        if (it == impl_->resources.end() || !it->second.buffer) return XMTL_ERR_NOT_FOUND;
        if (offset + size > it->second.byte_size) return XMTL_ERR_INVALID_ARG;
        it->second.last_used_seq = impl_->lru_clock++;
        void* dst = static_cast<uint8_t*>([it->second.buffer contents]) + offset;
        std::memcpy(dst, data, size);
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::upload_texture(const XmtlUploadTextureReq& req, const void* data) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        auto it = impl_->resources.find(req.res_id);
        if (it == impl_->resources.end() || !it->second.texture || !data) return XMTL_ERR_NOT_FOUND;
        id<MTLTexture> tex = it->second.texture;
        if (req.width == 0 || req.height == 0 || req.width > tex.width || req.height > tex.height) {
            return XMTL_ERR_INVALID_ARG;
        }
        it->second.last_used_seq = impl_->lru_clock++;
        [tex replaceRegion:MTLRegionMake2D(0, 0, req.width, req.height)
               mipmapLevel:req.mip_level
                 withBytes:data
               bytesPerRow:req.bytes_per_row];
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::readback_resource(
    uint64_t res_id,
    uint64_t offset,
    uint32_t size,
    std::vector<uint8_t>& out_data
) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        auto it = impl_->resources.find(res_id);
        if (it == impl_->resources.end()) return XMTL_ERR_NOT_FOUND;
        it->second.last_used_seq = impl_->lru_clock++;

        if (it->second.buffer) {
            if (offset + size > it->second.byte_size) return XMTL_ERR_INVALID_ARG;
            out_data.resize(size);
            const uint8_t* src = static_cast<const uint8_t*>([it->second.buffer contents]) + offset;
            std::memcpy(out_data.data(), src, size);
            return XMTL_OK;
        }

        if (it->second.texture) {
            id<MTLTexture> tex = it->second.texture;
            NSUInteger bpr = tex.width * bytes_per_pixel(tex.pixelFormat);
            NSUInteger total = bpr * tex.height;
            if (size > total) return XMTL_ERR_INVALID_ARG;
            std::vector<uint8_t> tmp(total);
            [tex getBytes:tmp.data()
              bytesPerRow:bpr
               fromRegion:MTLRegionMake2D(0, 0, tex.width, tex.height)
              mipmapLevel:0];
            out_data.assign(tmp.begin(), tmp.begin() + size);
            return XMTL_OK;
        }
        return XMTL_ERR_INTERNAL;
    }
}

XmtlStatus MetalBackend::bind_descriptor_table(const XmtlBindDescTableReq& req, uint64_t& out_table_id) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (req.count > 16) return XMTL_ERR_INVALID_ARG;

        uint64_t tid = req.table_id ? req.table_id : impl_->next_id++;
        DescriptorTableEntry& dt = impl_->desc_tables[tid];
        dt.count = req.count;
        for (uint32_t i = 0; i < req.count; ++i) {
            dt.entries[i] = req.entries[i];
        }

        // Build a compact GPU argument buffer encoding GPU addresses + resource metadata.
        struct GpuArgSlot {
            uint64_t gpu_address;
            uint64_t offset;
            uint32_t size;
            uint32_t type;
        };
        uint32_t argBytes = std::max<uint32_t>(req.count * sizeof(GpuArgSlot), 256);
        if (!dt.arg_buffer || dt.arg_buffer.length < argBytes) {
            dt.arg_buffer = [impl_->device newBufferWithLength:argBytes options:MTLResourceStorageModeShared];
        }
        GpuArgSlot* slots = static_cast<GpuArgSlot*>([dt.arg_buffer contents]);
        std::memset(slots, 0, argBytes);
        for (uint32_t i = 0; i < req.count; ++i) {
            slots[i].offset = req.entries[i].offset;
            slots[i].size = req.entries[i].size;
            slots[i].type = req.entries[i].desc_type;
            auto rit = impl_->resources.find(req.entries[i].res_id);
            if (rit != impl_->resources.end()) {
                rit->second.last_used_seq = impl_->lru_clock++;
                if (rit->second.buffer) {
                    slots[i].gpu_address = [rit->second.buffer gpuAddress] + req.entries[i].offset;
                } else if (rit->second.texture) {
                    if (@available(macOS 13.0, *)) {
                        slots[i].gpu_address = [rit->second.texture gpuResourceID]._impl;
                    }
                }
            }
        }
        out_table_id = tid;
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::create_swapchain(const XmtlCreateSwapchainReq& req, XmtlCreateSwapchainResp& resp) {
    @autoreleasepool {
        if (req.width == 0 || req.height == 0) return XMTL_ERR_INVALID_ARG;

        XmtlCreateResourceReq texReq{};
        texReq.kind = XMTL_RES_TEXTURE_2D;
        texReq.format = req.format ? req.format : XMTL_FMT_BGRA8_UNORM;
        texReq.width = req.width;
        texReq.height = req.height;
        texReq.mip_levels = 1;
        texReq.usage_flags = XMTL_RES_FLAG_RT;

        uint64_t bb_id = 0;
        XmtlStatus st = create_resource(texReq, bb_id);
        if (st != XMTL_OK) return st;

        SwapchainEntry sc;
        sc.width = req.width;
        sc.height = req.height;
        sc.format = to_metal_pixel_format(texReq.format);
        sc.headless = (req.headless != 0);
        sc.backbuffer_res_id = bb_id;

        if (!sc.headless) {
            id<MTLDevice> dev = impl_->device;
            NSString* nsTitle = [NSString stringWithUTF8String:(req.title[0] ? req.title : "Xbox Metal Host")];
            __block NSWindow* winOut = nil;
            __block CAMetalLayer* layerOut = nil;
            auto create_win = ^{
                [NSApplication sharedApplication];
                [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
                NSRect frame = NSMakeRect(120, 120, req.width, req.height);
                NSWindow* win = [[NSWindow alloc]
                    initWithContentRect:frame
                              styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable)
                                backing:NSBackingStoreBuffered
                                  defer:NO];
                [win setTitle:nsTitle];
                CAMetalLayer* layer = [CAMetalLayer layer];
                layer.device = dev;
                layer.pixelFormat = sc.format;
                layer.framebufferOnly = NO;
                layer.drawableSize = CGSizeMake(req.width, req.height);
                win.contentView.wantsLayer = YES;
                win.contentView.layer = layer;
                [win makeKeyAndOrderFront:nil];
                [NSApp activateIgnoringOtherApps:YES];
                winOut = win;
                layerOut = layer;
            };
            if ([NSThread isMainThread]) {
                create_win();
            } else {
                dispatch_sync(dispatch_get_main_queue(), create_win);
            }
            sc.window = winOut;
            sc.layer = layerOut;
        }

        std::lock_guard<std::mutex> lock(impl_->mu);
        uint64_t sc_id = impl_->next_id++;
        impl_->swapchains[sc_id] = sc;
        resp.swapchain_id = sc_id;
        resp.backbuffer_res_id = bb_id;
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::present(uint64_t swapchain_id) {
    @autoreleasepool {
        SwapchainEntry sc;
        id<MTLTexture> backbuffer = nil;
        {
            std::lock_guard<std::mutex> lock(impl_->mu);
            auto it = impl_->swapchains.find(swapchain_id);
            if (it == impl_->swapchains.end()) return XMTL_ERR_NOT_FOUND;
            sc = it->second;
            auto rit = impl_->resources.find(sc.backbuffer_res_id);
            if (rit == impl_->resources.end() || !rit->second.texture) return XMTL_ERR_NOT_FOUND;
            backbuffer = rit->second.texture;
        }

        if (sc.headless || !sc.layer) {
            return XMTL_OK;
        }

        id<CAMetalDrawable> drawable = [sc.layer nextDrawable];
        if (!drawable) return XMTL_OK;

        id<MTLCommandBuffer> cb = [impl_->cmd_queue commandBuffer];
        id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
        MTLSize copySize = MTLSizeMake(
            std::min(backbuffer.width, drawable.texture.width),
            std::min(backbuffer.height, drawable.texture.height),
            1
        );
        [blit copyFromTexture:backbuffer
                  sourceSlice:0
                  sourceLevel:0
                 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:copySize
                    toTexture:drawable.texture
             destinationSlice:0
             destinationLevel:0
            destinationOrigin:MTLOriginMake(0, 0, 0)];
        [blit endEncoding];
        [cb presentDrawable:drawable];
        [cb commit];
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::create_fence(uint64_t initial_value, uint64_t& out_fence_id) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (!impl_->device) return XMTL_ERR_INTERNAL;
        id<MTLSharedEvent> ev = [impl_->device newSharedEvent];
        if (!ev) return XMTL_ERR_INTERNAL;
        ev.signaledValue = initial_value;
        FenceEntry fe;
        fe.event = ev;
        fe.listener = [[MTLSharedEventListener alloc] initWithDispatchQueue:impl_->event_dispatch_q];
        out_fence_id = impl_->next_id++;
        impl_->fences[out_fence_id] = fe;
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::signal_fence(uint64_t fence_id, uint64_t value) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        auto it = impl_->fences.find(fence_id);
        if (it == impl_->fences.end()) return XMTL_ERR_NOT_FOUND;
        id<MTLCommandBuffer> cb = [impl_->cmd_queue commandBuffer];
        [cb encodeSignalEvent:it->second.event value:value];
        [cb commit];
        [cb waitUntilCompleted];
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::wait_fence(uint64_t fence_id, uint64_t value, uint32_t timeout_ms) {
    @autoreleasepool {
        FenceEntry fe;
        {
            std::lock_guard<std::mutex> lock(impl_->mu);
            auto it = impl_->fences.find(fence_id);
            if (it == impl_->fences.end()) return XMTL_ERR_NOT_FOUND;
            fe = it->second;
        }
        if (fe.event.signaledValue >= value) return XMTL_OK;

        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        [fe.event notifyListener:fe.listener
                         atValue:value
                           block:^(id<MTLSharedEvent> _Nonnull, uint64_t) {
                               dispatch_semaphore_signal(sem);
                           }];
        dispatch_time_t deadline = (timeout_ms == 0xFFFFFFFFu)
            ? DISPATCH_TIME_FOREVER
            : dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(timeout_ms) * NSEC_PER_MSEC);
        long r = dispatch_semaphore_wait(sem, deadline);
        return (r == 0) ? XMTL_OK : XMTL_ERR_INTERNAL;
    }
}

XmtlStatus MetalBackend::compile_shader(
    XmtlShaderFormat format,
    XmtlShaderStage stage,
    const void* code,
    uint32_t code_size,
    const std::string& entry_point,
    uint64_t& out_shader_id,
    std::string& out_error
) {
    @autoreleasepool {
        ShaderTranslateResult tr = translate_shader_to_msl(
            format, stage, static_cast<const uint8_t*>(code), code_size, entry_point
        );
        if (!tr.ok) {
            out_error = tr.diagnostics;
            return XMTL_ERR_SHADER_FAIL;
        }

        NSString* src = [[NSString alloc] initWithBytes:tr.msl_source.data()
                                                 length:tr.msl_source.size()
                                               encoding:NSUTF8StringEncoding];
        NSError* err = nil;
        id<MTLLibrary> lib = [impl_->device newLibraryWithSource:src options:nil error:&err];
        if (!lib) {
            out_error = err ? [[err localizedDescription] UTF8String] : "Metal shader compile error";
            return XMTL_ERR_SHADER_FAIL;
        }

        NSString* fnName = [NSString stringWithUTF8String:tr.entry_point.c_str()];
        id<MTLFunction> fn = [lib newFunctionWithName:fnName];
        if (!fn) {
            out_error = "Entry point not found in compiled Metal library: " + tr.entry_point;
            return XMTL_ERR_SHADER_FAIL;
        }

        std::lock_guard<std::mutex> lock(impl_->mu);
        ShaderEntry se;
        se.stage = stage;
        se.library = lib;
        se.function = fn;
        out_shader_id = impl_->next_id++;
        impl_->shaders[out_shader_id] = se;
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::create_pso(const XmtlCreatePsoReq& req, uint64_t& out_pso_id, std::string& out_error) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        PsoEntry pe;
        pe.is_compute = (req.is_compute != 0);
        NSError* err = nil;

        if (pe.is_compute) {
            auto it = impl_->shaders.find(req.vs_or_cs_id);
            if (it == impl_->shaders.end()) {
                out_error = "Compute shader handle not found";
                return XMTL_ERR_NOT_FOUND;
            }
            pe.compute_pso = [impl_->device newComputePipelineStateWithFunction:it->second.function error:&err];
            if (!pe.compute_pso) {
                out_error = err ? [[err localizedDescription] UTF8String] : "Compute PSO creation failed";
                return XMTL_ERR_SHADER_FAIL;
            }
        } else if (req.is_mesh && req.ms_id) {
            if (@available(macOS 15.0, *)) {
                auto msIt = impl_->shaders.find(req.ms_id);
                auto psIt = impl_->shaders.find(req.ps_id);
                if (msIt == impl_->shaders.end() || psIt == impl_->shaders.end()) {
                    out_error = "Mesh or Pixel shader handle not found";
                    return XMTL_ERR_NOT_FOUND;
                }
                MTLMeshRenderPipelineDescriptor* mdesc = [[MTLMeshRenderPipelineDescriptor alloc] init];
                mdesc.meshFunction = msIt->second.function;
                mdesc.fragmentFunction = psIt->second.function;
                mdesc.colorAttachments[0].pixelFormat = to_metal_pixel_format(req.rt_format ? req.rt_format : XMTL_FMT_BGRA8_UNORM);
                if (req.depth_format) {
                    mdesc.depthAttachmentPixelFormat = to_metal_pixel_format(req.depth_format);
                }
                pe.render_pso = [impl_->device newRenderPipelineStateWithMeshDescriptor:mdesc
                                                                                options:MTLPipelineOptionNone
                                                                             reflection:nil
                                                                                  error:&err];
                if (!pe.render_pso) {
                    out_error = err ? [[err localizedDescription] UTF8String] : "Mesh PSO creation failed";
                    return XMTL_ERR_SHADER_FAIL;
                }
            } else {
                out_error = "Mesh PSO requires macOS 15+";
                return XMTL_ERR_SHADER_FAIL;
            }
        } else {
            auto vsIt = impl_->shaders.find(req.vs_or_cs_id);
            auto psIt = impl_->shaders.find(req.ps_id);
            if (vsIt == impl_->shaders.end() || psIt == impl_->shaders.end()) {
                out_error = "Vertex or Pixel shader handle not found";
                return XMTL_ERR_NOT_FOUND;
            }
            MTLRenderPipelineDescriptor* desc = [[MTLRenderPipelineDescriptor alloc] init];
            desc.vertexFunction = vsIt->second.function;
            desc.fragmentFunction = psIt->second.function;
            desc.colorAttachments[0].pixelFormat = to_metal_pixel_format(req.rt_format ? req.rt_format : XMTL_FMT_BGRA8_UNORM);
            if (req.depth_format) {
                desc.depthAttachmentPixelFormat = to_metal_pixel_format(req.depth_format);
            }
            pe.render_pso = [impl_->device newRenderPipelineStateWithDescriptor:desc error:&err];
            if (!pe.render_pso) {
                out_error = err ? [[err localizedDescription] UTF8String] : "Render PSO creation failed";
                return XMTL_ERR_SHADER_FAIL;
            }
        }

        if (!pe.is_compute && (req.enable_depth_test || req.enable_depth_write)) {
            MTLDepthStencilDescriptor* dsDesc = [[MTLDepthStencilDescriptor alloc] init];
            dsDesc.depthCompareFunction = req.enable_depth_test ? MTLCompareFunctionLess : MTLCompareFunctionAlways;
            dsDesc.depthWriteEnabled = (req.enable_depth_write != 0);
            pe.depth_state = [impl_->device newDepthStencilStateWithDescriptor:dsDesc];
        }

        out_pso_id = impl_->next_id++;
        impl_->psos[out_pso_id] = pe;
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::submit_commands(const uint8_t* cmd_stream, uint32_t stream_len) {
    @autoreleasepool {
        if (!cmd_stream || stream_len == 0) return XMTL_OK;

        std::lock_guard<std::mutex> lock(impl_->mu);
        id<MTLCommandBuffer> cb = [impl_->cmd_queue commandBuffer];
        if (!cb) return XMTL_ERR_INTERNAL;

        id<MTLRenderCommandEncoder> renderEnc = nil;
        PsoEntry currentPso{};
        bool hasPso = false;
        id<MTLBuffer> activeIndexBuf = nil;
        uint64_t activeIndexOffset = 0;
        MTLIndexType activeIndexType = MTLIndexTypeUInt16;

        auto end_render_if_active = [&]() {
            if (renderEnc) {
                [renderEnc endEncoding];
                renderEnc = nil;
            }
        };

        size_t off = 0;
        while (off + sizeof(uint32_t) <= stream_len) {
            uint32_t cmd = 0;
            std::memcpy(&cmd, cmd_stream + off, sizeof(cmd));
            off += sizeof(uint32_t);

            switch (cmd) {
                case GPU_CMD_BEGIN_RENDER_PASS: {
                    if (off + sizeof(XmtlGpuCmdBeginPass) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdBeginPass bp{};
                    std::memcpy(&bp, cmd_stream + off, sizeof(bp));
                    off += sizeof(bp);
                    end_render_if_active();

                    auto it = impl_->resources.find(bp.target_res_id);
                    if (it == impl_->resources.end() || !it->second.texture) return XMTL_ERR_NOT_FOUND;
                    it->second.last_used_seq = impl_->lru_clock++;

                    MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                    rpd.colorAttachments[0].texture = it->second.texture;
                    rpd.colorAttachments[0].loadAction = bp.should_clear ? MTLLoadActionClear : MTLLoadActionLoad;
                    rpd.colorAttachments[0].storeAction = MTLStoreActionStore;
                    rpd.colorAttachments[0].clearColor = MTLClearColorMake(
                        bp.clear_rgba[0], bp.clear_rgba[1], bp.clear_rgba[2], bp.clear_rgba[3]
                    );

                    if (bp.depth_res_id != 0) {
                        auto dit = impl_->resources.find(bp.depth_res_id);
                        if (dit == impl_->resources.end() || !dit->second.texture) return XMTL_ERR_NOT_FOUND;
                        dit->second.last_used_seq = impl_->lru_clock++;
                        rpd.depthAttachment.texture = dit->second.texture;
                        rpd.depthAttachment.loadAction = bp.should_clear_depth ? MTLLoadActionClear : MTLLoadActionLoad;
                        rpd.depthAttachment.storeAction = MTLStoreActionDontCare;
                        rpd.depthAttachment.clearDepth = bp.clear_depth;
                    }

                    renderEnc = [cb renderCommandEncoderWithDescriptor:rpd];
                    if (hasPso && !currentPso.is_compute && currentPso.render_pso) {
                        [renderEnc setRenderPipelineState:currentPso.render_pso];
                        if (currentPso.depth_state) {
                            [renderEnc setDepthStencilState:currentPso.depth_state];
                        }
                    }
                    break;
                }
                case GPU_CMD_END_RENDER_PASS: {
                    end_render_if_active();
                    break;
                }
                case GPU_CMD_SET_PIPELINE: {
                    if (off + sizeof(uint64_t) > stream_len) return XMTL_ERR_INVALID_ARG;
                    uint64_t pso_id = 0;
                    std::memcpy(&pso_id, cmd_stream + off, sizeof(pso_id));
                    off += sizeof(pso_id);
                    auto it = impl_->psos.find(pso_id);
                    if (it == impl_->psos.end()) return XMTL_ERR_NOT_FOUND;
                    currentPso = it->second;
                    hasPso = true;
                    if (renderEnc && !currentPso.is_compute && currentPso.render_pso) {
                        [renderEnc setRenderPipelineState:currentPso.render_pso];
                        if (currentPso.depth_state) {
                            [renderEnc setDepthStencilState:currentPso.depth_state];
                        }
                    }
                    break;
                }
                case GPU_CMD_SET_VERTEX_BUF: {
                    if (off + sizeof(XmtlGpuCmdSetVertexBuf) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdSetVertexBuf vb{};
                    std::memcpy(&vb, cmd_stream + off, sizeof(vb));
                    off += sizeof(vb);
                    auto it = impl_->resources.find(vb.res_id);
                    if (it == impl_->resources.end() || !it->second.buffer) return XMTL_ERR_NOT_FOUND;
                    it->second.last_used_seq = impl_->lru_clock++;
                    if (renderEnc) {
                        [renderEnc setVertexBuffer:it->second.buffer offset:vb.offset atIndex:vb.slot];
                    }
                    break;
                }
                case GPU_CMD_SET_INDEX_BUF: {
                    if (off + sizeof(XmtlGpuCmdSetIndexBuf) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdSetIndexBuf ib{};
                    std::memcpy(&ib, cmd_stream + off, sizeof(ib));
                    off += sizeof(ib);
                    auto it = impl_->resources.find(ib.res_id);
                    if (it == impl_->resources.end() || !it->second.buffer) return XMTL_ERR_NOT_FOUND;
                    it->second.last_used_seq = impl_->lru_clock++;
                    activeIndexBuf = it->second.buffer;
                    activeIndexOffset = ib.offset;
                    activeIndexType = (ib.index_format == 1) ? MTLIndexTypeUInt32 : MTLIndexTypeUInt16;
                    break;
                }
                case GPU_CMD_SET_TEXTURE: {
                    if (off + sizeof(XmtlGpuCmdSetTexture) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdSetTexture st{};
                    std::memcpy(&st, cmd_stream + off, sizeof(st));
                    off += sizeof(st);
                    auto it = impl_->resources.find(st.res_id);
                    if (it == impl_->resources.end() || !it->second.texture) return XMTL_ERR_NOT_FOUND;
                    it->second.last_used_seq = impl_->lru_clock++;
                    if (renderEnc) {
                        [renderEnc setFragmentTexture:it->second.texture atIndex:st.slot];
                        [renderEnc setFragmentSamplerState:(st.sampler_filter ? impl_->sampler_linear : impl_->sampler_nearest)
                                                   atIndex:st.slot];
                    }
                    break;
                }
                case GPU_CMD_SET_VIEWPORT: {
                    if (off + sizeof(XmtlGpuCmdViewport) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdViewport vp{};
                    std::memcpy(&vp, cmd_stream + off, sizeof(vp));
                    off += sizeof(vp);
                    if (renderEnc) {
                        [renderEnc setViewport:(MTLViewport){vp.x, vp.y, vp.width, vp.height, vp.min_depth, vp.max_depth}];
                    }
                    break;
                }
                case GPU_CMD_SET_SCISSOR: {
                    if (off + sizeof(XmtlGpuCmdScissor) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdScissor sc{};
                    std::memcpy(&sc, cmd_stream + off, sizeof(sc));
                    off += sizeof(sc);
                    if (renderEnc) {
                        [renderEnc setScissorRect:(MTLScissorRect){sc.x, sc.y, sc.width, sc.height}];
                    }
                    break;
                }
                case GPU_CMD_SET_ROOT_CONST: {
                    if (off + sizeof(XmtlGpuCmdSetRootConst) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdSetRootConst rc{};
                    std::memcpy(&rc, cmd_stream + off, sizeof(rc));
                    off += sizeof(rc);
                    if (renderEnc && rc.num_32bit_values <= 16) {
                        [renderEnc setVertexBytes:rc.values length:rc.num_32bit_values * 4 atIndex:rc.slot];
                        [renderEnc setFragmentBytes:rc.values length:rc.num_32bit_values * 4 atIndex:rc.slot];
                    }
                    break;
                }
                case GPU_CMD_SET_ROOT_CBV: {
                    if (off + sizeof(XmtlGpuCmdSetRootCbv) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdSetRootCbv cbv{};
                    std::memcpy(&cbv, cmd_stream + off, sizeof(cbv));
                    off += sizeof(cbv);
                    auto it = impl_->resources.find(cbv.res_id);
                    if (it == impl_->resources.end() || !it->second.buffer) return XMTL_ERR_NOT_FOUND;
                    it->second.last_used_seq = impl_->lru_clock++;
                    if (renderEnc) {
                        [renderEnc setVertexBuffer:it->second.buffer offset:cbv.offset atIndex:cbv.slot];
                        [renderEnc setFragmentBuffer:it->second.buffer offset:cbv.offset atIndex:cbv.slot];
                    }
                    break;
                }
                case GPU_CMD_SET_DESC_TABLE: {
                    if (off + sizeof(XmtlGpuCmdSetDescTable) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdSetDescTable dtCmd{};
                    std::memcpy(&dtCmd, cmd_stream + off, sizeof(dtCmd));
                    off += sizeof(dtCmd);
                    auto dtIt = impl_->desc_tables.find(dtCmd.table_id);
                    if (dtIt == impl_->desc_tables.end()) return XMTL_ERR_NOT_FOUND;
                    const DescriptorTableEntry& dt = dtIt->second;
                    if (renderEnc && dt.arg_buffer) {
                        [renderEnc setVertexBuffer:dt.arg_buffer offset:0 atIndex:dtCmd.slot];
                        [renderEnc setFragmentBuffer:dt.arg_buffer offset:0 atIndex:dtCmd.slot];
                        for (uint32_t i = 0; i < dt.count; ++i) {
                            auto rit = impl_->resources.find(dt.entries[i].res_id);
                            if (rit == impl_->resources.end()) continue;
                            MTLResourceUsage u = (dt.entries[i].desc_type == XMTL_DESC_UAV)
                                ? (MTLResourceUsageRead | MTLResourceUsageWrite)
                                : MTLResourceUsageRead;
                            if (rit->second.buffer) [renderEnc useResource:rit->second.buffer usage:u stages:MTLRenderStageVertex | MTLRenderStageFragment];
                            if (rit->second.texture) [renderEnc useResource:rit->second.texture usage:u stages:MTLRenderStageFragment];
                        }
                    }
                    break;
                }
                case GPU_CMD_DRAW_INSTANCED: {
                    if (off + sizeof(XmtlGpuCmdDraw) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdDraw d{};
                    std::memcpy(&d, cmd_stream + off, sizeof(d));
                    off += sizeof(d);
                    if (renderEnc) {
                        [renderEnc drawPrimitives:MTLPrimitiveTypeTriangle
                                      vertexStart:d.start_vertex
                                      vertexCount:d.vertex_count
                                    instanceCount:d.instance_count ? d.instance_count : 1
                                     baseInstance:d.start_instance];
                    }
                    break;
                }
                case GPU_CMD_DRAW_INDEXED: {
                    if (off + sizeof(XmtlGpuCmdDrawIndexed) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdDrawIndexed di{};
                    std::memcpy(&di, cmd_stream + off, sizeof(di));
                    off += sizeof(di);
                    if (renderEnc && activeIndexBuf) {
                        NSUInteger elemSize = (activeIndexType == MTLIndexTypeUInt32) ? 4 : 2;
                        [renderEnc drawIndexedPrimitives:MTLPrimitiveTypeTriangle
                                              indexCount:di.index_count
                                               indexType:activeIndexType
                                             indexBuffer:activeIndexBuf
                                       indexBufferOffset:activeIndexOffset + di.start_index * elemSize
                                           instanceCount:di.instance_count ? di.instance_count : 1
                                              baseVertex:di.base_vertex
                                            baseInstance:di.start_instance];
                    }
                    break;
                }
                case GPU_CMD_DISPATCH: {
                    if (off + sizeof(XmtlGpuCmdDispatch) + sizeof(uint64_t) * 2 > stream_len) {
                        return XMTL_ERR_INVALID_ARG;
                    }
                    XmtlGpuCmdDispatch dp{};
                    uint64_t out_buf_id = 0, in_buf_id = 0;
                    std::memcpy(&dp, cmd_stream + off, sizeof(dp));
                    off += sizeof(dp);
                    std::memcpy(&out_buf_id, cmd_stream + off, sizeof(out_buf_id));
                    off += sizeof(out_buf_id);
                    std::memcpy(&in_buf_id, cmd_stream + off, sizeof(in_buf_id));
                    off += sizeof(in_buf_id);

                    end_render_if_active();
                    if (!hasPso || !currentPso.is_compute || !currentPso.compute_pso) {
                        return XMTL_ERR_INVALID_ARG;
                    }
                    auto outIt = impl_->resources.find(out_buf_id);
                    auto inIt = impl_->resources.find(in_buf_id);
                    if (outIt == impl_->resources.end() || inIt == impl_->resources.end()) {
                        return XMTL_ERR_NOT_FOUND;
                    }
                    outIt->second.last_used_seq = impl_->lru_clock++;
                    inIt->second.last_used_seq = impl_->lru_clock++;
                    id<MTLComputeCommandEncoder> comp = [cb computeCommandEncoder];
                    [comp setComputePipelineState:currentPso.compute_pso];
                    [comp setBuffer:outIt->second.buffer offset:0 atIndex:0];
                    [comp setBuffer:inIt->second.buffer offset:0 atIndex:1];
                    MTLSize grid = MTLSizeMake(std::max(dp.tg_x, 1u), std::max(dp.tg_y, 1u), std::max(dp.tg_z, 1u));
                    NSUInteger w = currentPso.compute_pso.threadExecutionWidth;
                    MTLSize tg = MTLSizeMake(std::min<NSUInteger>(w, grid.width), 1, 1);
                    [comp dispatchThreads:grid threadsPerThreadgroup:tg];
                    [comp endEncoding];
                    break;
                }
                case GPU_CMD_DISPATCH_MESH: {
                    if (off + sizeof(XmtlGpuCmdDispatch) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdDispatch dp{};
                    std::memcpy(&dp, cmd_stream + off, sizeof(dp));
                    off += sizeof(dp);
                    if (@available(macOS 15.0, *)) {
                        if (renderEnc) {
                            [renderEnc drawMeshThreadgroups:MTLSizeMake(std::max(dp.tg_x, 1u), std::max(dp.tg_y, 1u), std::max(dp.tg_z, 1u))
                                threadsPerObjectThreadgroup:MTLSizeMake(1, 1, 1)
                                  threadsPerMeshThreadgroup:MTLSizeMake(32, 1, 1)];
                        }
                    }
                    break;
                }
                case GPU_CMD_COPY_BUFFER: {
                    if (off + sizeof(XmtlGpuCmdCopyBuf) > stream_len) return XMTL_ERR_INVALID_ARG;
                    XmtlGpuCmdCopyBuf cp{};
                    std::memcpy(&cp, cmd_stream + off, sizeof(cp));
                    off += sizeof(cp);
                    end_render_if_active();
                    auto dstIt = impl_->resources.find(cp.dst_id);
                    auto srcIt = impl_->resources.find(cp.src_id);
                    if (dstIt == impl_->resources.end() || srcIt == impl_->resources.end() ||
                        !dstIt->second.buffer || !srcIt->second.buffer) {
                        return XMTL_ERR_NOT_FOUND;
                    }
                    dstIt->second.last_used_seq = impl_->lru_clock++;
                    srcIt->second.last_used_seq = impl_->lru_clock++;
                    id<MTLBlitCommandEncoder> blit = [cb blitCommandEncoder];
                    [blit copyFromBuffer:srcIt->second.buffer
                            sourceOffset:cp.src_offset
                                toBuffer:dstIt->second.buffer
                       destinationOffset:cp.dst_offset
                                    size:cp.size];
                    [blit endEncoding];
                    break;
                }
                case GPU_CMD_BARRIER: {
                    break;
                }
                default:
                    return XMTL_ERR_INVALID_ARG;
            }
        }

        end_render_if_active();
        [cb commit];
        [cb waitUntilCompleted];
        return (cb.status == MTLCommandBufferStatusCompleted) ? XMTL_OK : XMTL_ERR_INTERNAL;
    }
}

XmtlStatus MetalBackend::build_blas(const XmtlBuildBlasReq& req, uint64_t& out_blas_id) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        if (!impl_->info.supports_raytracing) return XMTL_ERR_INTERNAL;
        auto it = impl_->resources.find(req.vertex_res_id);
        if (it == impl_->resources.end() || !it->second.buffer) return XMTL_ERR_NOT_FOUND;
        if (req.vertex_count < 3 || req.vertex_stride < 12) return XMTL_ERR_INVALID_ARG;

        MTLAccelerationStructureTriangleGeometryDescriptor* geom =
            [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
        geom.vertexBuffer = it->second.buffer;
        geom.vertexStride = req.vertex_stride;
        geom.triangleCount = req.vertex_count / 3;

        MTLPrimitiveAccelerationStructureDescriptor* accelDesc =
            [MTLPrimitiveAccelerationStructureDescriptor descriptor];
        accelDesc.geometryDescriptors = @[geom];

        MTLAccelerationStructureSizes sizes = [impl_->device accelerationStructureSizesWithDescriptor:accelDesc];
        id<MTLAccelerationStructure> blas = [impl_->device newAccelerationStructureWithSize:sizes.accelerationStructureSize];
        id<MTLBuffer> scratch = [impl_->device newBufferWithLength:sizes.buildScratchBufferSize
                                                           options:MTLResourceStorageModePrivate];
        if (!blas || !scratch) return XMTL_ERR_OUT_OF_MEMORY;

        id<MTLCommandBuffer> cb = [impl_->cmd_queue commandBuffer];
        id<MTLAccelerationStructureCommandEncoder> enc = [cb accelerationStructureCommandEncoder];
        [enc buildAccelerationStructure:blas descriptor:accelDesc scratchBuffer:scratch scratchBufferOffset:0];
        [enc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];
        if (cb.status != MTLCommandBufferStatusCompleted) return XMTL_ERR_INTERNAL;

        out_blas_id = impl_->next_id++;
        impl_->blas_map[out_blas_id] = BlasEntry{blas};
        return XMTL_OK;
    }
}

XmtlStatus MetalBackend::trace_rays_test(uint64_t blas_id, float& out_hit_distance) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        auto bit = impl_->blas_map.find(blas_id);
        if (bit == impl_->blas_map.end() || !bit->second.blas) return XMTL_ERR_NOT_FOUND;

        MTLInstanceAccelerationStructureDescriptor* tlasDesc =
            [MTLInstanceAccelerationStructureDescriptor descriptor];
        tlasDesc.instancedAccelerationStructures = @[bit->second.blas];
        tlasDesc.instanceCount = 1;

        id<MTLBuffer> instBuf = [impl_->device newBufferWithLength:sizeof(MTLAccelerationStructureInstanceDescriptor)
                                                           options:MTLResourceStorageModeShared];
        MTLAccelerationStructureInstanceDescriptor* inst =
            static_cast<MTLAccelerationStructureInstanceDescriptor*>([instBuf contents]);
        std::memset(inst, 0, sizeof(*inst));
        inst->transformationMatrix.columns[0] = MTLPackedFloat3Make(1, 0, 0);
        inst->transformationMatrix.columns[1] = MTLPackedFloat3Make(0, 1, 0);
        inst->transformationMatrix.columns[2] = MTLPackedFloat3Make(0, 0, 1);
        inst->transformationMatrix.columns[3] = MTLPackedFloat3Make(0, 0, 0);
        inst->mask = 0xFF;
        inst->accelerationStructureIndex = 0;
        tlasDesc.instanceDescriptorBuffer = instBuf;

        MTLAccelerationStructureSizes tSizes = [impl_->device accelerationStructureSizesWithDescriptor:tlasDesc];
        id<MTLAccelerationStructure> tlas = [impl_->device newAccelerationStructureWithSize:tSizes.accelerationStructureSize];
        id<MTLBuffer> scratch = [impl_->device newBufferWithLength:tSizes.buildScratchBufferSize
                                                           options:MTLResourceStorageModePrivate];
        if (!tlas || !scratch) return XMTL_ERR_OUT_OF_MEMORY;

        static const char* rt_msl =
            "#include <metal_stdlib>\n"
            "#include <metal_raytracing>\n"
            "using namespace metal;\n"
            "using namespace metal::raytracing;\n"
            "kernel void rt_probe(instance_acceleration_structure tlas [[buffer(0)]],\n"
            "                     device float* out_dist [[buffer(1)]],\n"
            "                     uint tid [[thread_position_in_grid]]) {\n"
            "    if (tid > 0) return;\n"
            "    ray r(float3(0.0f, 0.0f, -2.0f), float3(0.0f, 0.0f, 1.0f));\n"
            "    intersector<triangle_data, instancing> inter;\n"
            "    auto hit = inter.intersect(r, tlas);\n"
            "    out_dist[0] = (hit.type == intersection_type::triangle) ? hit.distance : -1.0f;\n"
            "}\n";

        NSError* err = nil;
        id<MTLLibrary> lib = [impl_->device newLibraryWithSource:[NSString stringWithUTF8String:rt_msl]
                                                         options:nil
                                                           error:&err];
        if (!lib) return XMTL_ERR_SHADER_FAIL;
        id<MTLFunction> fn = [lib newFunctionWithName:@"rt_probe"];
        id<MTLComputePipelineState> pso = [impl_->device newComputePipelineStateWithFunction:fn error:&err];
        if (!pso) return XMTL_ERR_SHADER_FAIL;

        id<MTLBuffer> outBuf = [impl_->device newBufferWithLength:16 options:MTLResourceStorageModeShared];

        id<MTLCommandBuffer> cb = [impl_->cmd_queue commandBuffer];
        id<MTLAccelerationStructureCommandEncoder> aenc = [cb accelerationStructureCommandEncoder];
        [aenc buildAccelerationStructure:tlas descriptor:tlasDesc scratchBuffer:scratch scratchBufferOffset:0];
        [aenc endEncoding];

        id<MTLComputeCommandEncoder> cenc = [cb computeCommandEncoder];
        [cenc setComputePipelineState:pso];
        [cenc setAccelerationStructure:tlas atBufferIndex:0];
        [cenc useResource:bit->second.blas usage:MTLResourceUsageRead];
        [cenc setBuffer:outBuf offset:0 atIndex:1];
        [cenc dispatchThreads:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
        [cenc endEncoding];
        [cb commit];
        [cb waitUntilCompleted];

        out_hit_distance = *static_cast<const float*>([outBuf contents]);
        return (cb.status == MTLCommandBufferStatusCompleted) ? XMTL_OK : XMTL_ERR_INTERNAL;
    }
}

XmtlStatus MetalBackend::dstorage_read(const XmtlDStorageReadReq& req) {
    @autoreleasepool {
        std::lock_guard<std::mutex> lock(impl_->mu);
        auto it = impl_->resources.find(req.dst_res_id);
        if (it == impl_->resources.end() || !it->second.buffer) return XMTL_ERR_NOT_FOUND;
        uint32_t out_len = (req.compression != XMTL_COMP_NONE && req.uncompressed_size > 0)
            ? req.uncompressed_size : req.size;
        if (req.dst_offset + out_len > it->second.byte_size) return XMTL_ERR_INVALID_ARG;
        it->second.last_used_seq = impl_->lru_clock++;

        NSString* pathStr = [NSString stringWithUTF8String:req.unix_path];
        if (!pathStr || ![[NSFileManager defaultManager] fileExistsAtPath:pathStr]) {
            return XMTL_ERR_NOT_FOUND;
        }

        uint8_t* dst = static_cast<uint8_t*>([it->second.buffer contents]) + req.dst_offset;

        if (req.compression != XMTL_COMP_NONE) {
            std::vector<uint8_t> compressed(req.size);
            FILE* f = std::fopen(req.unix_path, "rb");
            if (!f) return XMTL_ERR_IO;
            if (std::fseek(f, static_cast<long>(req.file_offset), SEEK_SET) != 0 ||
                std::fread(compressed.data(), 1, req.size, f) != req.size) {
                std::fclose(f);
                return XMTL_ERR_IO;
            }
            std::fclose(f);

            compression_algorithm alg = COMPRESSION_ZLIB;
            if (req.compression == XMTL_COMP_LZ4) alg = COMPRESSION_LZ4;
            else if (req.compression == XMTL_COMP_LZFSE) alg = COMPRESSION_LZFSE;

            size_t decoded = compression_decode_buffer(dst, out_len, compressed.data(), compressed.size(), nullptr, alg);
            return (decoded == out_len) ? XMTL_OK : XMTL_ERR_IO;
        }

        if (@available(macOS 13.0, *)) {
            if (impl_->io_queue) {
                NSError* err = nil;
                NSURL* url = [NSURL fileURLWithPath:pathStr];
                id<MTLIOFileHandle> fh = [impl_->device newIOFileHandleWithURL:url error:&err];
                if (fh) {
                    id<MTLIOCommandBuffer> iocb = [impl_->io_queue commandBuffer];
                    [iocb loadBuffer:it->second.buffer
                              offset:req.dst_offset
                                size:req.size
                        sourceHandle:fh
                  sourceHandleOffset:req.file_offset];
                    [iocb commit];
                    [iocb waitUntilCompleted];
                    if (iocb.status == MTLIOStatusComplete) {
                        return XMTL_OK;
                    }
                }
            }
        }

        FILE* f = std::fopen(req.unix_path, "rb");
        if (!f) return XMTL_ERR_IO;
        if (std::fseek(f, static_cast<long>(req.file_offset), SEEK_SET) != 0) {
            std::fclose(f);
            return XMTL_ERR_IO;
        }
        size_t nread = std::fread(dst, 1, req.size, f);
        std::fclose(f);
        return (nread == req.size) ? XMTL_OK : XMTL_ERR_IO;
    }
}

static void xmtl_audio_cb(void* inUserData, AudioQueueRef inAQ, AudioQueueBufferRef inBuffer) {
    (void)inUserData;
    AudioQueueFreeBuffer(inAQ, inBuffer);
}

XmtlStatus MetalBackend::submit_audio_pcm(const XmtlAudioPcmReq& req, const void* pcm_data) {
    if (!pcm_data || req.data_size == 0 || req.channels == 0 || req.sample_rate == 0) {
        return XMTL_ERR_INVALID_ARG;
    }
    std::lock_guard<std::mutex> lock(impl_->mu);
    if (!impl_->audio_queue || impl_->audio_sample_rate != req.sample_rate || impl_->audio_channels != req.channels) {
        if (impl_->audio_queue) {
            AudioQueueStop(impl_->audio_queue, true);
            AudioQueueDispose(impl_->audio_queue, true);
            impl_->audio_queue = nullptr;
        }
        AudioStreamBasicDescription fmt{};
        fmt.mSampleRate = req.sample_rate;
        fmt.mFormatID = kAudioFormatLinearPCM;
        fmt.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
        fmt.mBitsPerChannel = req.bits_per_sample ? req.bits_per_sample : 16;
        fmt.mChannelsPerFrame = req.channels;
        fmt.mBytesPerFrame = fmt.mChannelsPerFrame * (fmt.mBitsPerChannel / 8);
        fmt.mFramesPerPacket = 1;
        fmt.mBytesPerPacket = fmt.mBytesPerFrame;
        OSStatus os = AudioQueueNewOutput(&fmt, xmtl_audio_cb, nullptr, nullptr, nullptr, 0, &impl_->audio_queue);
        if (os != noErr || !impl_->audio_queue) return XMTL_ERR_INTERNAL;
        impl_->audio_sample_rate = req.sample_rate;
        impl_->audio_channels = req.channels;
        AudioQueueStart(impl_->audio_queue, nullptr);
    }

    AudioQueueBufferRef buf = nullptr;
    if (AudioQueueAllocateBuffer(impl_->audio_queue, req.data_size, &buf) != noErr || !buf) {
        return XMTL_ERR_OUT_OF_MEMORY;
    }
    std::memcpy(buf->mAudioData, pcm_data, req.data_size);
    buf->mAudioDataByteSize = req.data_size;
    OSStatus enq = AudioQueueEnqueueBuffer(impl_->audio_queue, buf, 0, nullptr);
    return (enq == noErr) ? XMTL_OK : XMTL_ERR_INTERNAL;
}

XmtlGameInputState MetalBackend::poll_gameinput() {
    @autoreleasepool {
        XmtlGameInputState st{};
        NSArray<GCController*>* controllers = [GCController controllers];
        st.connected_count = static_cast<uint32_t>(controllers.count);
        if (controllers.count > 0) {
            GCExtendedGamepad* gp = controllers[0].extendedGamepad;
            if (gp) {
                st.left_stick_x = gp.leftThumbstick.xAxis.value;
                st.left_stick_y = gp.leftThumbstick.yAxis.value;
                st.right_stick_x = gp.rightThumbstick.xAxis.value;
                st.right_stick_y = gp.rightThumbstick.yAxis.value;
                st.left_trigger = gp.leftTrigger.value;
                st.right_trigger = gp.rightTrigger.value;
                if (gp.buttonA.pressed) st.buttons_mask |= (1u << 0);
                if (gp.buttonB.pressed) st.buttons_mask |= (1u << 1);
                if (gp.buttonX.pressed) st.buttons_mask |= (1u << 2);
                if (gp.buttonY.pressed) st.buttons_mask |= (1u << 3);
                if (gp.leftShoulder.pressed) st.buttons_mask |= (1u << 4);
                if (gp.rightShoulder.pressed) st.buttons_mask |= (1u << 5);
                if (gp.dpad.up.pressed) st.buttons_mask |= (1u << 6);
                if (gp.dpad.down.pressed) st.buttons_mask |= (1u << 7);
                if (gp.dpad.left.pressed) st.buttons_mask |= (1u << 8);
                if (gp.dpad.right.pressed) st.buttons_mask |= (1u << 9);
            }
        }
        return st;
    }
}

XmtlStatus MetalBackend::attach_shm(const char* unix_path, uint32_t size) {
    if (!unix_path || size < XMTL_SHM_HDR_PAD + 1024) return XMTL_ERR_INVALID_ARG;
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->detach_shm();

    int fd = ::open(unix_path, O_RDWR, 0600);
    if (fd < 0) return XMTL_ERR_NOT_FOUND;

    struct stat st{};
    if (::fstat(fd, &st) != 0 || static_cast<size_t>(st.st_size) < size) {
        ::close(fd);
        return XMTL_ERR_INVALID_ARG;
    }

    void* ptr = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    if (ptr == MAP_FAILED) return XMTL_ERR_IO;

    impl_->shm_ptr = ptr;
    impl_->shm_size = size;
    return XMTL_OK;
}

XmtlStatus MetalBackend::drain_shm(uint32_t& out_packets_processed) {
    out_packets_processed = 0;
    void* shm = nullptr;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        shm = impl_->shm_ptr;
    }
    if (!shm) return XMTL_ERR_NOT_FOUND;

    std::vector<uint8_t> buf(512 * 1024);
    XmtlShmPacketHeader pkt{};
    while (xmtl_shm_pop(shm, &pkt, buf.data(), static_cast<uint32_t>(buf.size()))) {
        if (pkt.opcode == OP_SUBMIT_CMDS) {
            submit_commands(buf.data(), pkt.payload_len);
        } else if (pkt.opcode == OP_UPLOAD_BUFFER && pkt.payload_len >= sizeof(XmtlUploadBufferReq)) {
            XmtlUploadBufferReq req{};
            std::memcpy(&req, buf.data(), sizeof(req));
            if (pkt.payload_len >= sizeof(req) + req.size) {
                upload_buffer(req.res_id, req.offset, buf.data() + sizeof(req), req.size);
            }
        }
        out_packets_processed++;
    }
    return XMTL_OK;
}

} // namespace xmtl
