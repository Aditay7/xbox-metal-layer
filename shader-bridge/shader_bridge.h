#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "../include/xbox_metal_protocol.h"

namespace xmtl {

struct DxbcChunk {
    char fourcc[5]{};
    std::vector<uint8_t> data;
};

struct DxbcContainer {
    bool valid = false;
    uint32_t total_size = 0;
    std::vector<DxbcChunk> chunks;
    bool has_dxil = false;
    bool has_shex = false;
    bool has_rts0 = false;
};

struct ShaderTranslateResult {
    bool ok = false;
    std::string msl_source;
    std::string entry_point;
    std::string diagnostics;
    uint32_t decoded_instructions = 0;
};

/// Parse a Microsoft DXBC container header and extract its chunks.
DxbcContainer parse_dxbc_container(const uint8_t* bytes, size_t size);

/// Decode AMD RDNA2 machine instructions into Metal Shading Language (MSL).
ShaderTranslateResult translate_rdna2_to_msl(
    const uint8_t* code,
    size_t size,
    XmtlShaderStage stage,
    const std::string& entry_point
);

/// Unified shader translation dispatcher for MSL, DXBC, DXIL, and RDNA2.
ShaderTranslateResult translate_shader_to_msl(
    XmtlShaderFormat format,
    XmtlShaderStage stage,
    const uint8_t* code,
    size_t size,
    const std::string& entry_point
);

} // namespace xmtl
