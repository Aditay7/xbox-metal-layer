#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "../include/xbox_metal_protocol.h"

namespace xmtl {

enum class IrOpKind {
    Nop,
    Label,
    Branch,
    CondBranchScc,
    Barrier,
    EndPgm,
    AssignSsa,
    SetScc,
    SetVcc,
    SaveAndExec,
    RestoreExec,
    LdsRead,
    LdsWrite,
    BufferLoad,
    BufferStore,
    ScalarLoad,
    ImageSample
};

struct IrInstr {
    size_t pc = 0;
    IrOpKind kind = IrOpKind::Nop;
    uint32_t dst_reg = 0;
    bool dst_is_vgpr = false;
    bool guarded_by_exec = false;
    std::string ssa_name;
    std::string expr;
    std::string extra;
    size_t branch_target_pc = 0;
    bool branch_on_true = true;
};

struct Rdna2IrProgram {
    XmtlShaderStage stage = XmtlShaderStage::XMTL_STAGE_COMPUTE;
    std::string entry_point;
    bool uses_lds = false;
    bool uses_exec_mask = false;
    bool uses_image = false;
    bool uses_srv_buffer = false;
    bool hit_endpgm = false;
    std::vector<IrInstr> instructions;
    std::string diagnostics;
};

/// Stage 1: Decode RDNA2 machine bytecode into an explicit SSA-tagged IR.
Rdna2IrProgram lift_rdna2_to_ir(
    const uint8_t* code,
    size_t size,
    XmtlShaderStage stage,
    const std::string& entry_point
);

/// Stage 2: Run EXEC-mask structurization and emit Metal Shading Language (MSL).
std::string lower_ir_to_msl(const Rdna2IrProgram& ir);

} // namespace xmtl
