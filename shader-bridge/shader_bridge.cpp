#include "shader_bridge.h"
#include "rdna2_ir.h"

#include <dlfcn.h>
#include <cstring>
#include <string>

namespace xmtl {

namespace {

inline uint32_t read_u32(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

std::string sanitize_ident(const std::string& s, const char* fallback) {
    if (s.empty()) return fallback;
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    if (out.empty() || (out[0] >= '0' && out[0] <= '9')) out.insert(out.begin(), '_');
    return out;
}

bool has_metal_shader_converter() {
    static int checked = -1;
    if (checked == -1) {
        void* h = dlopen("libmetalirconverter.dylib", RTLD_LAZY);
        checked = (h != nullptr) ? 1 : 0;
        if (h) dlclose(h);
    }
    return checked == 1;
}

} // namespace

DxbcContainer parse_dxbc_container(const uint8_t* bytes, size_t size) {
    DxbcContainer container;
    if (!bytes || size < 32) return container;
    if (std::memcmp(bytes, "DXBC", 4) != 0) return container;

    uint32_t total_size = read_u32(bytes + 24);
    uint32_t chunk_count = read_u32(bytes + 28);
    if (total_size > size || chunk_count > 128 || 32 + chunk_count * 4 > size) {
        return container;
    }

    container.total_size = total_size;
    for (uint32_t i = 0; i < chunk_count; ++i) {
        uint32_t off = read_u32(bytes + 32 + i * 4);
        if (off + 8 > size) return container;
        uint32_t chunk_size = read_u32(bytes + off + 4);
        if (off + 8 + chunk_size > size) return container;

        DxbcChunk chunk;
        std::memcpy(chunk.fourcc, bytes + off, 4);
        chunk.fourcc[4] = '\0';
        chunk.data.assign(bytes + off + 8, bytes + off + 8 + chunk_size);

        if (std::memcmp(chunk.fourcc, "DXIL", 4) == 0) container.has_dxil = true;
        if (std::memcmp(chunk.fourcc, "SHEX", 4) == 0 ||
            std::memcmp(chunk.fourcc, "SHDR", 4) == 0) container.has_shex = true;
        if (std::memcmp(chunk.fourcc, "RTS0", 4) == 0) container.has_rts0 = true;

        container.chunks.push_back(std::move(chunk));
    }
    container.valid = true;
    return container;
}

ShaderTranslateResult translate_rdna2_to_msl(
    const uint8_t* code,
    size_t size,
    XmtlShaderStage stage,
    const std::string& entry_point
) {
    ShaderTranslateResult res;
    Rdna2IrProgram ir = lift_rdna2_to_ir(code, size, stage, entry_point);
    res.entry_point = ir.entry_point;
    res.decoded_instructions = static_cast<uint32_t>(ir.instructions.size());
    res.diagnostics = ir.diagnostics;
    if (ir.instructions.empty() && !ir.hit_endpgm) {
        return res;
    }
    res.msl_source = lower_ir_to_msl(ir);
    res.ok = true;
    return res;
}

ShaderTranslateResult translate_shader_to_msl(
    XmtlShaderFormat format,
    XmtlShaderStage stage,
    const uint8_t* code,
    size_t size,
    const std::string& entry_point
) {
    ShaderTranslateResult res;
    res.entry_point = sanitize_ident(entry_point, "main0");

    if (!code || size == 0) {
        res.diagnostics = "Empty shader payload";
        return res;
    }

    switch (format) {
        case XMTL_SHADER_MSL: {
            res.ok = true;
            res.msl_source.assign(reinterpret_cast<const char*>(code), size);
            res.decoded_instructions = 1;
            return res;
        }
        case XMTL_SHADER_RDNA2:
            return translate_rdna2_to_msl(code, size, stage, res.entry_point);

        case XMTL_SHADER_DXBC: {
            DxbcContainer c = parse_dxbc_container(code, size);
            if (!c.valid) {
                res.diagnostics = "Invalid DXBC container";
                return res;
            }
            if (c.has_dxil) {
                res.diagnostics = has_metal_shader_converter()
                    ? "DXBC/DXIL detected; libmetalirconverter available for IR lowering"
                    : "DXBC contains DXIL bitcode; install Apple metal-shaderconverter SDK for full DXIL lowering";
                return res;
            }
            res.diagnostics = "DXBC container parsed (" + std::to_string(c.chunks.size()) + " chunks)";
            return res;
        }

        case XMTL_SHADER_DXIL:
            res.diagnostics = has_metal_shader_converter()
                ? "DXIL bitcode detected; libmetalirconverter available"
                : "Raw DXIL bitcode requires Apple metal-shaderconverter SDK (libmetalirconverter.dylib)";
            return res;

        default:
            res.diagnostics = "Unknown shader format";
            return res;
    }
}

} // namespace xmtl
