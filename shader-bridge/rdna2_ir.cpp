#include "rdna2_ir.h"

#include <cstring>
#include <iomanip>
#include <sstream>
#include <unordered_set>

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

std::string src_expr(uint32_t src_field, const uint8_t* code, size_t size, size_t& pc, bool as_float) {
    if (src_field < 106) {
        std::ostringstream os;
        os << (as_float ? "as_type<float>(s[" : "s[") << src_field << (as_float ? "])" : "]");
        return os.str();
    }
    if (src_field >= 256 && src_field < 512) {
        uint32_t vgpr = src_field - 256;
        std::ostringstream os;
        os << (as_float ? "as_type<float>(v[" : "v[") << vgpr << (as_float ? "])" : "]");
        return os.str();
    }
    if (src_field >= 128 && src_field <= 192) {
        int32_t imm = static_cast<int32_t>(src_field - 128);
        return as_float ? (std::to_string(imm) + ".0f") : (std::to_string(imm) + "u");
    }
    if (src_field >= 193 && src_field <= 208) {
        int32_t imm = -static_cast<int32_t>(src_field - 192);
        return as_float ? (std::to_string(imm) + ".0f")
                        : ("as_type<uint>(int(" + std::to_string(imm) + "))");
    }
    switch (src_field) {
        case 106: return as_float ? "0.0f" : "(vcc_lane ? 1u : 0u)";
        case 124: return as_float ? "as_type<float>(m0)" : "m0";
        case 126: return as_float ? "0.0f" : "(exec_lane ? 1u : 0u)";
        case 240: return as_float ? "0.5f" : "0x3f000000u";
        case 241: return as_float ? "-0.5f" : "0xbf000000u";
        case 242: return as_float ? "1.0f" : "0x3f800000u";
        case 243: return as_float ? "-1.0f" : "0xbf800000u";
        case 244: return as_float ? "2.0f" : "0x40000000u";
        case 245: return as_float ? "-2.0f" : "0xc0000000u";
        case 246: return as_float ? "4.0f" : "0x40800000u";
        case 247: return as_float ? "-4.0f" : "0xc0800000u";
        case 251: return as_float ? "0.0f" : "(scc ? 1u : 0u)";
        case 255: {
            if (pc + 4 <= size) {
                uint32_t lit = read_u32(code + pc);
                pc += 4;
                std::ostringstream os;
                os << (as_float ? "as_type<float>(0x" : "0x")
                   << std::hex << lit << (as_float ? "u)" : "u");
                return os.str();
            }
            break;
        }
        default: break;
    }
    return as_float ? "0.0f" : "0u";
}

} // namespace

Rdna2IrProgram lift_rdna2_to_ir(
    const uint8_t* code,
    size_t size,
    XmtlShaderStage stage,
    const std::string& entry_point
) {
    Rdna2IrProgram prog;
    prog.stage = stage;
    prog.entry_point = sanitize_ident(entry_point, "xmtl_rdna2_main");

    if (!code || size < 4 || (size % 4) != 0) {
        prog.diagnostics = "Invalid RDNA2 bytecode size";
        return prog;
    }

    std::unordered_set<size_t> branch_targets;
    for (size_t scan = 0; scan + 4 <= size; scan += 4) {
        uint32_t w = read_u32(code + scan);
        if ((w & 0xFF800000u) == 0xBF800000u) {
            uint32_t op = (w >> 16) & 0x7Fu;
            if (op == 2 || op == 4 || op == 5) {
                int16_t simm16 = static_cast<int16_t>(w & 0xFFFFu);
                int64_t target = static_cast<int64_t>(scan + 4) + static_cast<int64_t>(simm16) * 4;
                if (target >= 0 && static_cast<size_t>(target) < size) {
                    branch_targets.insert(static_cast<size_t>(target));
                }
            }
        }
    }

    std::ostringstream diag;
    size_t pc = 0;
    uint32_t ssa_counter = 0;
    bool exec_narrowed = false;

    auto next_ssa = [&]() -> std::string {
        return "ssa_" + std::to_string(ssa_counter++);
    };

    while (pc + 4 <= size) {
        if (branch_targets.count(pc)) {
            IrInstr lbl;
            lbl.pc = pc;
            lbl.kind = IrOpKind::Label;
            prog.instructions.push_back(std::move(lbl));
        }

        size_t insn_pc = pc;
        uint32_t insn = read_u32(code + pc);
        pc += 4;

        // 1) SOPP
        if ((insn & 0xFF800000u) == 0xBF800000u) {
            uint32_t op = (insn >> 16) & 0x7Fu;
            int16_t simm16 = static_cast<int16_t>(insn & 0xFFFFu);
            if (op == 0) continue;
            if (op == 1) {
                prog.hit_endpgm = true;
                IrInstr end;
                end.pc = insn_pc;
                end.kind = IrOpKind::EndPgm;
                prog.instructions.push_back(std::move(end));
                break;
            }
            if (op == 2 || op == 4 || op == 5) {
                int64_t target = static_cast<int64_t>(insn_pc + 4) + static_cast<int64_t>(simm16) * 4;
                if (target >= 0 && static_cast<size_t>(target) < size) {
                    IrInstr br;
                    br.pc = insn_pc;
                    br.kind = (op == 2) ? IrOpKind::Branch : IrOpKind::CondBranchScc;
                    br.branch_target_pc = static_cast<size_t>(target);
                    br.branch_on_true = (op == 5);
                    prog.instructions.push_back(std::move(br));
                }
                continue;
            }
            if (op == 10 || op == 12) {
                IrInstr bar;
                bar.pc = insn_pc;
                bar.kind = IrOpKind::Barrier;
                prog.instructions.push_back(std::move(bar));
                continue;
            }
            diag << "SOPP op=" << op << "; ";
            continue;
        }

        // 2) VOPC (bits 31:25 == 0b0111110 -> 0x7C000000 mask 0xFE000000)
        if ((insn & 0xFE000000u) == 0x7C000000u) {
            uint32_t op    = (insn >> 17) & 0xFFu;
            uint32_t vsrc1 = (insn >> 9) & 0xFFu;
            uint32_t src0  = insn & 0x1FFu;
            std::string f0 = src_expr(src0, code, size, pc, true);
            std::string f1 = src_expr(256 + vsrc1, code, size, pc, true);
            std::string u0 = src_expr(src0, code, size, pc, false);
            std::string u1 = src_expr(256 + vsrc1, code, size, pc, false);

            IrInstr cmp;
            cmp.pc = insn_pc;
            cmp.kind = IrOpKind::SetVcc;
            cmp.guarded_by_exec = exec_narrowed;
            switch (op) {
                case 0x01: cmp.expr = "(" + f0 + " < " + f1 + ")"; break;   // v_cmp_lt_f32
                case 0x02: cmp.expr = "(" + f0 + " == " + f1 + ")"; break;  // v_cmp_eq_f32
                case 0x04: cmp.expr = "(" + f0 + " > " + f1 + ")"; break;   // v_cmp_gt_f32
                case 0x81: cmp.expr = "(as_type<int>(" + u0 + ") < as_type<int>(" + u1 + "))"; break;  // v_cmp_lt_i32
                case 0x82: cmp.expr = "(" + u0 + " == " + u1 + ")"; break;  // v_cmp_eq_i32
                case 0x84: cmp.expr = "(as_type<int>(" + u0 + ") > as_type<int>(" + u1 + "))"; break;  // v_cmp_gt_i32
                default:
                    diag << "Unsupported VOPC op=0x" << std::hex << op << std::dec << "; ";
                    cmp.expr = "false";
                    break;
            }
            prog.instructions.push_back(std::move(cmp));
            continue;
        }

        // 3) VOP3 (64-bit: 0xD4000000..0xD7FF0000)
        if ((insn & 0xFC000000u) == 0xD4000000u && pc + 4 <= size) {
            uint32_t word1 = read_u32(code + pc);
            pc += 4;
            uint32_t vdst = insn & 0xFFu;
            uint32_t op   = (insn >> 16) & 0x3FFu;
            uint32_t src0 = word1 & 0x1FFu;
            uint32_t src1 = (word1 >> 9) & 0x1FFu;
            uint32_t src2 = (word1 >> 18) & 0x1FFu;
            std::string f0 = src_expr(src0, code, size, pc, true);
            std::string f1 = src_expr(src1, code, size, pc, true);
            std::string f2 = src_expr(src2, code, size, pc, true);
            std::string u0 = src_expr(src0, code, size, pc, false);
            std::string u1 = src_expr(src1, code, size, pc, false);
            std::string u2 = src_expr(src2, code, size, pc, false);

            IrInstr node;
            node.pc = insn_pc;
            node.kind = IrOpKind::AssignSsa;
            node.dst_reg = vdst;
            node.dst_is_vgpr = true;
            node.guarded_by_exec = exec_narrowed;
            node.ssa_name = next_ssa();
            if (op == 0x141 || op == 0x16B) {
                node.expr = "as_type<uint>(fma(" + f0 + ", " + f1 + ", " + f2 + "))";
            } else if (op == 0x169) {
                node.expr = u0 + " * " + u1;
            } else if (op == 0x148) {
                node.expr = "(" + u0 + " >> (" + u1 + " & 31u)) & ((1u << (" + u2 + " & 31u)) - 1u)";
            } else {
                diag << "Unsupported VOP3 op=0x" << std::hex << op << std::dec << "; ";
                continue;
            }
            prog.instructions.push_back(std::move(node));
            continue;
        }

        // 4) DS (64-bit LDS: 0xD8000000)
        if ((insn & 0xFC000000u) == 0xD8000000u && pc + 4 <= size) {
            uint32_t word1 = read_u32(code + pc);
            pc += 4;
            prog.uses_lds = true;
            uint32_t op    = (insn >> 18) & 0xFFu;
            uint32_t off0  = insn & 0xFFFFu;
            uint32_t addr  = word1 & 0xFFu;
            uint32_t data0 = (word1 >> 8) & 0xFFu;
            uint32_t vdst  = (word1 >> 24) & 0xFFu;

            IrInstr node;
            node.pc = insn_pc;
            node.guarded_by_exec = exec_narrowed;
            std::string idxExpr = "((v[" + std::to_string(addr) + "] + " + std::to_string(off0) + "u) >> 2) & 1023u";
            if (op == 13) {
                node.kind = IrOpKind::LdsWrite;
                node.expr = idxExpr;
                node.extra = "v[" + std::to_string(data0) + "]";
                prog.instructions.push_back(std::move(node));
            } else if (op == 54) {
                node.kind = IrOpKind::LdsRead;
                node.dst_reg = vdst;
                node.dst_is_vgpr = true;
                node.ssa_name = next_ssa();
                node.expr = "lds[" + idxExpr + "]";
                prog.instructions.push_back(std::move(node));
            } else {
                diag << "Unsupported DS op=" << op << "; ";
            }
            continue;
        }

        // 5) MUBUF (64-bit vector buffer load/store: bits 31:26 == 0b111000 -> 0xE0000000)
        if ((insn & 0xFC000000u) == 0xE0000000u && pc + 4 <= size) {
            uint32_t word1 = read_u32(code + pc);
            pc += 4;
            prog.uses_srv_buffer = true;
            uint32_t op    = (insn >> 18) & 0x7Fu;
            uint32_t vaddr = word1 & 0xFFu;
            uint32_t vdata = (word1 >> 8) & 0xFFu;
            if (op == 20) { // buffer_load_dword
                IrInstr ld;
                ld.pc = insn_pc;
                ld.kind = IrOpKind::BufferLoad;
                ld.dst_reg = vdata;
                ld.dst_is_vgpr = true;
                ld.guarded_by_exec = exec_narrowed;
                ld.ssa_name = next_ssa();
                ld.expr = "srv_buf[(v[" + std::to_string(vaddr) + "] >> 2) & 1023u]";
                prog.instructions.push_back(std::move(ld));
            } else if (op == 28) { // buffer_store_dword
                IrInstr st;
                st.pc = insn_pc;
                st.kind = IrOpKind::BufferStore;
                st.guarded_by_exec = exec_narrowed;
                st.expr = "(v[" + std::to_string(vaddr) + "] >> 2) & 1023u";
                st.extra = "v[" + std::to_string(vdata) + "]";
                prog.instructions.push_back(std::move(st));
            } else {
                diag << "Unsupported MUBUF op=" << op << "; ";
            }
            continue;
        }

        // 6) MIMG image_sample (64-bit: bits 31:26 == 0b111100 -> 0xF0000000)
        if ((insn & 0xFC000000u) == 0xF0000000u && pc + 4 <= size) {
            uint32_t word1 = read_u32(code + pc);
            pc += 4;
            prog.uses_image = true;
            uint32_t vaddr = word1 & 0xFFu;
            uint32_t vdata = (word1 >> 8) & 0xFFu;
            IrInstr img;
            img.pc = insn_pc;
            img.kind = IrOpKind::ImageSample;
            img.dst_reg = vdata;
            img.dst_is_vgpr = true;
            img.guarded_by_exec = exec_narrowed;
            img.ssa_name = next_ssa();
            img.expr = "as_type<uint>(tex0.sample(smp0, float2(as_type<float>(v[" +
                       std::to_string(vaddr) + "]), as_type<float>(v[" +
                       std::to_string(vaddr + 1) + "]))).x)";
            prog.instructions.push_back(std::move(img));
            continue;
        }

        // 7) VOP1 (0x7E000000)
        if ((insn & 0xFE000000u) == 0x7E000000u) {
            uint32_t vdst = (insn >> 17) & 0xFFu;
            uint32_t op   = (insn >> 9) & 0xFFu;
            uint32_t src0 = insn & 0x1FFu;
            std::string u0 = src_expr(src0, code, size, pc, false);
            std::string f0 = src_expr(src0, code, size, pc, true);
            IrInstr node;
            node.pc = insn_pc;
            node.kind = IrOpKind::AssignSsa;
            node.dst_reg = vdst;
            node.dst_is_vgpr = true;
            node.guarded_by_exec = exec_narrowed;
            node.ssa_name = next_ssa();
            switch (op) {
                case 1:  node.expr = u0; break;
                case 5:  node.expr = "as_type<uint>(float(as_type<int>(" + u0 + ")))"; break;
                case 6:  node.expr = "as_type<uint>(float(" + u0 + "))"; break;
                case 8:  node.expr = "as_type<uint>(int(" + f0 + "))"; break;
                case 32: node.expr = "as_type<uint>(fract(" + f0 + "))"; break;
                case 36: node.expr = "as_type<uint>(floor(" + f0 + "))"; break;
                case 42: node.expr = "as_type<uint>(1.0f / " + f0 + ")"; break;
                case 46: node.expr = "as_type<uint>(rsqrt(" + f0 + "))"; break;
                case 51: node.expr = "as_type<uint>(sqrt(" + f0 + "))"; break;
                case 55: node.expr = "~" + u0; break;
                default: diag << "Unsupported VOP1 op=" << op << "; "; continue;
            }
            prog.instructions.push_back(std::move(node));
            continue;
        }

        // 8) VOP2 (bit 31 == 0)
        if ((insn & 0x80000000u) == 0u) {
            uint32_t op    = (insn >> 25) & 0x3Fu;
            uint32_t vdst  = (insn >> 17) & 0xFFu;
            uint32_t vsrc1 = (insn >> 9) & 0xFFu;
            uint32_t src0  = insn & 0x1FFu;
            std::string lhs  = src_expr(src0, code, size, pc, true);
            std::string rhs  = src_expr(256 + vsrc1, code, size, pc, true);
            std::string ulhs = src_expr(src0, code, size, pc, false);
            std::string urhs = src_expr(256 + vsrc1, code, size, pc, false);

            IrInstr node;
            node.pc = insn_pc;
            node.kind = IrOpKind::AssignSsa;
            node.dst_reg = vdst;
            node.dst_is_vgpr = true;
            node.guarded_by_exec = exec_narrowed;
            node.ssa_name = next_ssa();
            switch (op) {
                case 1:  node.expr = "select(" + ulhs + ", " + urhs + ", vcc_lane)"; break; // v_cndmask_b32
                case 3:  node.expr = "as_type<uint>(" + lhs + " + " + rhs + ")"; break;
                case 4:  node.expr = "as_type<uint>(" + lhs + " - " + rhs + ")"; break;
                case 8:  node.expr = "as_type<uint>(" + lhs + " * " + rhs + ")"; break;
                case 15: node.expr = "as_type<uint>(min(" + lhs + ", " + rhs + "))"; break;
                case 16: node.expr = "as_type<uint>(max(" + lhs + ", " + rhs + "))"; break;
                case 24: node.expr = ulhs + " >> (" + urhs + " & 31u)"; break;
                case 26: node.expr = ulhs + " << (" + urhs + " & 31u)"; break;
                case 27: node.expr = ulhs + " & " + urhs; break;
                case 28: node.expr = ulhs + " | " + urhs; break;
                case 29: node.expr = ulhs + " ^ " + urhs; break;
                case 37: node.expr = ulhs + " + " + urhs; break;
                case 38: node.expr = ulhs + " - " + urhs; break;
                case 43: node.expr = "as_type<uint>(fma(" + lhs + ", " + rhs + ", as_type<float>(v[" + std::to_string(vdst) + "])))"; break;
                default: diag << "Unsupported VOP2 op=" << op << "; "; continue;
            }
            prog.instructions.push_back(std::move(node));
            continue;
        }

        // 9) SOP1 (0xBE800000) — includes s_and_saveexec_b64 (op=0x24)
        if ((insn & 0xFF800000u) == 0xBE800000u) {
            uint32_t sdst  = (insn >> 16) & 0x7Fu;
            uint32_t op    = (insn >> 8) & 0xFFu;
            uint32_t ssrc0 = insn & 0xFFu;
            std::string a = src_expr(ssrc0, code, size, pc, false);
            if (op == 0x24) { // s_and_saveexec_b64
                prog.uses_exec_mask = true;
                exec_narrowed = true;
                IrInstr ex;
                ex.pc = insn_pc;
                ex.kind = IrOpKind::SaveAndExec;
                ex.dst_reg = sdst;
                ex.expr = "(" + a + " != 0u)";
                prog.instructions.push_back(std::move(ex));
            } else if (op == 0 || op == 1) { // s_mov_b32 / s_mov_b64
                if (sdst == 126) { // restoring exec
                    exec_narrowed = false;
                    IrInstr re;
                    re.pc = insn_pc;
                    re.kind = IrOpKind::RestoreExec;
                    re.expr = "(" + a + " != 0u)";
                    prog.instructions.push_back(std::move(re));
                } else {
                    IrInstr node;
                    node.pc = insn_pc;
                    node.kind = IrOpKind::AssignSsa;
                    node.dst_reg = sdst;
                    node.ssa_name = next_ssa();
                    node.expr = a;
                    prog.instructions.push_back(std::move(node));
                }
            } else if (op == 4) {
                IrInstr node;
                node.pc = insn_pc;
                node.kind = IrOpKind::AssignSsa;
                node.dst_reg = sdst;
                node.ssa_name = next_ssa();
                node.expr = "~" + a;
                prog.instructions.push_back(std::move(node));
            } else {
                diag << "Unsupported SOP1 op=" << op << "; ";
            }
            continue;
        }

        // 10) SOPC (0xBF000000)
        if ((insn & 0xFF800000u) == 0xBF000000u) {
            uint32_t op    = (insn >> 16) & 0x7Fu;
            uint32_t ssrc1 = (insn >> 8) & 0xFFu;
            uint32_t ssrc0 = insn & 0xFFu;
            std::string a = src_expr(ssrc0, code, size, pc, false);
            std::string b = src_expr(ssrc1, code, size, pc, false);
            IrInstr node;
            node.pc = insn_pc;
            node.kind = IrOpKind::SetScc;
            if (op == 0) node.expr = "(" + a + " == " + b + ")";
            else if (op == 2) node.expr = "(as_type<int>(" + a + ") > as_type<int>(" + b + "))";
            else if (op == 4) node.expr = "(as_type<int>(" + a + ") < as_type<int>(" + b + "))";
            else { diag << "Unsupported SOPC op=" << op << "; "; continue; }
            prog.instructions.push_back(std::move(node));
            continue;
        }

        // 11) SOPK (0xB0000000)
        if ((insn & 0xF0000000u) == 0xB0000000u &&
            (insn & 0xFF800000u) != 0xBE800000u &&
            (insn & 0xFF800000u) != 0xBF000000u &&
            (insn & 0xFF800000u) != 0xBF800000u) {
            uint32_t op   = (insn >> 23) & 0x1Fu;
            uint32_t sdst = (insn >> 16) & 0x7Fu;
            int16_t imm   = static_cast<int16_t>(insn & 0xFFFFu);
            IrInstr node;
            node.pc = insn_pc;
            node.kind = IrOpKind::AssignSsa;
            node.dst_reg = sdst;
            node.ssa_name = next_ssa();
            if (op == 0) node.expr = "as_type<uint>(int(" + std::to_string(imm) + "))";
            else if (op == 14) node.expr = "s[" + std::to_string(sdst) + "] + as_type<uint>(int(" + std::to_string(imm) + "))";
            else if (op == 15) node.expr = "s[" + std::to_string(sdst) + "] * as_type<uint>(int(" + std::to_string(imm) + "))";
            else { diag << "Unsupported SOPK op=" << op << "; "; continue; }
            prog.instructions.push_back(std::move(node));
            continue;
        }

        // 12) SOP2 (0x80000000)
        if ((insn & 0xC0000000u) == 0x80000000u) {
            uint32_t op    = (insn >> 23) & 0x7Fu;
            uint32_t sdst  = (insn >> 16) & 0x7Fu;
            uint32_t ssrc1 = (insn >> 8) & 0xFFu;
            uint32_t ssrc0 = insn & 0xFFu;
            std::string a = src_expr(ssrc0, code, size, pc, false);
            std::string b = src_expr(ssrc1, code, size, pc, false);
            IrInstr node;
            node.pc = insn_pc;
            node.kind = IrOpKind::AssignSsa;
            node.dst_reg = sdst;
            node.ssa_name = next_ssa();
            switch (op) {
                case 0: case 2: node.expr = a + " + " + b; break;
                case 1: case 3: node.expr = a + " - " + b; break;
                case 12: node.expr = a + " & " + b; break;
                case 14: node.expr = a + " | " + b; break;
                case 16: node.expr = a + " ^ " + b; break;
                case 28: node.expr = a + " << (" + b + " & 31u)"; break;
                case 29: node.expr = a + " >> (" + b + " & 31u)"; break;
                case 36: node.expr = "as_type<uint>(as_type<int>(" + a + ") * as_type<int>(" + b + "))"; break;
                default: diag << "Unsupported SOP2 op=" << op << "; "; continue;
            }
            prog.instructions.push_back(std::move(node));
            continue;
        }

        diag << "Unhandled RDNA2 word=0x" << std::hex << insn << std::dec << "; ";
    }

    if (!prog.hit_endpgm) diag << "Warning: no s_endpgm; ";
    prog.diagnostics = diag.str();
    return prog;
}

std::string lower_ir_to_msl(const Rdna2IrProgram& ir) {
    std::ostringstream body;
    for (const auto& insn : ir.instructions) {
        const char* indent = (insn.guarded_by_exec && ir.uses_exec_mask) ? "        " : "    ";
        bool open_guard = (insn.guarded_by_exec && ir.uses_exec_mask);

        if (insn.kind == IrOpKind::Label) {
            body << "L_" << insn.pc << ":\n";
            continue;
        }
        if (insn.kind == IrOpKind::EndPgm) {
            body << "    // s_endpgm\n";
            break;
        }
        if (insn.kind == IrOpKind::Branch) {
            body << "    goto L_" << insn.branch_target_pc << ";\n";
            continue;
        }
        if (insn.kind == IrOpKind::CondBranchScc) {
            body << "    if (" << (insn.branch_on_true ? "scc" : "!scc")
                 << ") goto L_" << insn.branch_target_pc << ";\n";
            continue;
        }
        if (insn.kind == IrOpKind::Barrier) {
            body << "    threadgroup_barrier(mem_flags::mem_device | mem_flags::mem_threadgroup);\n";
            continue;
        }
        if (insn.kind == IrOpKind::SaveAndExec) {
            body << "    s[" << insn.dst_reg << "] = (exec_lane ? 1u : 0u);\n"
                 << "    exec_lane = exec_lane && " << insn.expr << ";\n";
            continue;
        }
        if (insn.kind == IrOpKind::RestoreExec) {
            body << "    exec_lane = " << insn.expr << ";\n";
            continue;
        }
        if (insn.kind == IrOpKind::SetScc) {
            body << "    scc = " << insn.expr << ";\n";
            continue;
        }

        if (open_guard) body << "    if (exec_lane) {\n";

        switch (insn.kind) {
            case IrOpKind::SetVcc:
                body << indent << "vcc_lane = " << insn.expr << ";\n";
                break;
            case IrOpKind::AssignSsa:
            case IrOpKind::LdsRead:
            case IrOpKind::BufferLoad:
            case IrOpKind::ImageSample: {
                const char* regArr = insn.dst_is_vgpr ? "v[" : "s[";
                body << indent << "uint " << insn.ssa_name << " = " << insn.expr << ";\n"
                     << indent << regArr << insn.dst_reg << "] = " << insn.ssa_name << ";\n";
                break;
            }
            case IrOpKind::LdsWrite:
                body << indent << "lds[" << insn.expr << "] = " << insn.extra << ";\n";
                break;
            case IrOpKind::BufferStore:
                body << indent << "out_buf[" << insn.expr << "] = " << insn.extra << ";\n";
                break;
            default:
                break;
        }

        if (open_guard) body << "    }\n";
    }

    std::ostringstream msl;
    msl << "#include <metal_stdlib>\nusing namespace metal;\n\n";

    if (ir.stage == XmtlShaderStage::XMTL_STAGE_COMPUTE) {
        msl << "kernel void " << ir.entry_point << "(\n"
            << "    device uint* out_buf [[buffer(0)]],\n"
            << "    constant uint* in_buf [[buffer(1)]]"
            << (ir.uses_srv_buffer ? ",\n    device const uint* srv_buf [[buffer(2)]]" : "")
            << (ir.uses_image ? ",\n    texture2d<float> tex0 [[texture(0)]],\n    sampler smp0 [[sampler(0)]]" : "")
            << ",\n    uint tid [[thread_position_in_grid]])\n"
            << "{\n"
            << "    uint s[32] = {0};\n"
            << "    uint v[32] = {0};\n"
            << "    uint m0 = 0;\n"
            << "    bool scc = false;\n"
            << "    bool vcc_lane = false;\n"
            << "    bool exec_lane = true;\n"
            << (ir.uses_lds ? "    threadgroup uint lds[1024];\n" : "")
            << "    v[0] = tid;\n"
            << "    v[1] = in_buf[tid];\n"
            << body.str()
            << "    out_buf[tid] = v[2];\n"
            << "}\n";
    } else if (ir.stage == XmtlShaderStage::XMTL_STAGE_VERTEX) {
        msl << "struct XmtlVsOut { float4 pos [[position]]; float4 color; };\n\n"
            << "vertex XmtlVsOut " << ir.entry_point << "(uint vid [[vertex_id]]) {\n"
            << "    uint s[16] = {0}; uint v[16] = {0}; uint m0 = 0;\n"
            << "    bool scc = false; bool vcc_lane = false; bool exec_lane = true;\n"
            << "    v[0] = vid;\n"
            << body.str()
            << "    XmtlVsOut o;\n"
            << "    o.pos = float4(as_type<float>(v[1]), as_type<float>(v[2]), 0.0f, 1.0f);\n"
            << "    o.color = float4(1.0f, 0.45f, 0.15f, 1.0f);\n"
            << "    return o;\n"
            << "}\n";
    } else {
        msl << "fragment float4 " << ir.entry_point << "() {\n"
            << "    uint s[16] = {0}; uint v[16] = {0}; uint m0 = 0;\n"
            << "    bool scc = false; bool vcc_lane = false; bool exec_lane = true;\n"
            << body.str()
            << "    return float4(as_type<float>(v[0]), as_type<float>(v[1]), as_type<float>(v[2]), 1.0f);\n"
            << "}\n";
    }
    return msl.str();
}

} // namespace xmtl
