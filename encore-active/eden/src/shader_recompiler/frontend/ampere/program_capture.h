// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <exception>
#include <optional>
#include <span>
#include <vector>

#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/frontend/ampere/maxwell_image.h"

namespace Shader::Ampere {
class ProgramCaptureState {
public:
    enum class Result { Continue, Complete, InvalidTarget };
    static constexpr u32 MaximumInstructions = 65536;

    Result Observe(const Instruction& instruction, u32 index) {
        if (index < exit_prefix.size()) {
            exit_prefix[index] = instruction;
            if (index + 1 == exit_prefix.size()) {
                if (const auto target = StaticAtExitTarget(exit_prefix))
                    last_forward_target = std::max(last_forward_target, *target);
            }
        }
        const u32 opcode = instruction.Bits(0, 12);
        const bool unconditional = instruction.Bits(12, 4) == 7;
        if (opcode == 0x944 || opcode == 0x947 || opcode == 0x945) {
            // BRA stores its convergence mode in the low two bits of the
            // relative word. Those bits are not part of the byte offset.
            const u64 raw =
                (instruction.words[1] & (opcode == 0x947 ? ~3U : ~0U)) |
                (u64{instruction.words[2] & 0x3ffff} << 32);
            const s64 relative = opcode == 0x945 ? static_cast<s32>(instruction.words[1])
                                                : static_cast<s64>(raw << 14) >> 14;
            const s64 target = s64{index} * 16 + 16 + relative;
            if (target < 0 || target % 16 || target >= MaximumInstructions * 16)
                return Result::InvalidTarget;
            // The lowerer deliberately falls through BRA.DIV mode 2. Capture
            // must not chase a target that execution will never take.
            const bool diverged_only =
                opcode == 0x947 && instruction.Bits(32, 2) == 2;
            // CALL.REL.NOINC (bit 86) pushes no return address. The native
            // compiler uses it as a forward transfer; waiting for a RET makes
            // capture run into the following shader and eventually reject it.
            const bool noinc_call =
                opcode == 0x944 && (instruction.words[2] & 0x400000U) != 0;
            if (opcode == 0x944 && !noinc_call && unconditional) {
                last_call_target =
                    std::max(last_call_target, static_cast<u32>(target / 16));
            } else if (!diverged_only) {
                last_forward_target =
                    std::max(last_forward_target, static_cast<u32>(target / 16));
            }
            // Native compilers close jump-table programs and some out-of-line
            // blocks with an unconditional branch to themselves. Once every
            // direct target has been covered, that branch is the end marker.
            if (opcode == 0x947 && unconditional && !diverged_only &&
                instruction.Bits(87, 4) == 7 && target == s64{index} * 16 &&
                (computed_branch ||
                 (exit_seen && index >= last_forward_target &&
                  index >= last_call_target))) {
                return Result::Complete;
            }
        }
        const bool unconditional_exit =
            opcode == 0x94d && unconditional && instruction.Bits(87, 4) == 7 &&
            !instruction.Bits(84, 2);
        exit_seen |= unconditional_exit;
        if (opcode == 0x949 || opcode == 0x958) {
            computed_branch = true;
        }
        // A BRX/BRXU capture closes on its canonical self-branch, not on an
        // earlier EXIT whose later targets are supplied by the jump table.
        if (computed_branch) {
            return Result::Continue;
        }
        if (unconditional_exit && index >= last_forward_target) {
            if (!last_call_target) return Result::Complete;
            main_exited = true;
        }
        if (opcode == 0x950 && unconditional && main_exited &&
            index >= last_call_target && index >= last_forward_target)
            return Result::Complete;
        return Result::Continue;
    }

private:
    std::array<Instruction, 5> exit_prefix{};
    u32 last_call_target{};
    u32 last_forward_target{};
    bool main_exited{};
    bool computed_branch{};
    bool exit_seen{};
};

// A BRX selects among its blocks through a constant-buffer table, so the furthest block can lie past the first
// EXIT that ends the linear capture. The capture is extended through it and the per-BRX target lists are
// reported to the environment. The tables are neither validated nor rejected (entries that are not source
// addresses are ignored) and the translators still decide what is acceptable.
struct CaptureIndirectBranch {
    u32 index;       // instruction index of the BRX
    u32 cbuf_index;  // constant bank holding the table
    u32 cbuf_offset; // byte offset of the first entry
    u32 entries;
    // Signed base of the BRX PC relative to code start. Code-relative
    // tables encode 0; tables whose words include the 0x80 graphics
    // header encode -0x80. This is part of the branch encoding, never a
    // guess made from CBUF values.
    s64 pc_base{};
};

struct CaptureIndirectTable {
    u32 branch{};
    u32 cbuf_index{};
    u32 cbuf_offset{};
    std::vector<u32> values;  // raw table words
    std::vector<u32> targets; // sorted distinct instruction indices inside the capture
};

struct CaptureIndirectResult {
    u32 base{};
    bool extended{};
    std::vector<CaptureIndirectTable> tables;
};

inline s64 CaptureRelativeOffset48(const Instruction& instruction) {
    const u64 raw = u64{instruction.words[1] & ~3U} | (u64{instruction.words[2] & 0x3ffffU} << 32);
    return static_cast<s64>(raw << 14) >> 14;
}

// Ordinary CBUF banks use the 64-KiB Ampere window; the native NVN2
// root-bank selectors 24..31 instead address eight independent 256-byte
// register tables. Never treat a root index as a GMMU bank or let a jump
// table wrap into the next root table.
[[nodiscard]] inline bool TrackedIndirectTableInBounds(u32 bank, u32 offset,
                                                      u32 entries) {
    const bool root_table = bank >= 24 && bank <= 31;
    const u32 window = root_table ? 256U : 0x10000U;
    return entries >= 1 && entries <= 16 && (root_table || bank < 18) &&
           !(offset & 3U) && offset <= window - entries * sizeof(u32);
}

// Native Ampere register-write classification for jump-table selector
// tracking, adapted from the reviewed Eglantine Ampere control-flow tracker
// (WritesDouble, IsControlFlowOpcode, IsUniformRegWriterOpcode,
// InstructionWritesUniform/Gpr/Pred). A false result must be a proof: only
// reviewed opcodes whose destination fields are known are classified, and
// control-flow or predicate-only writers never count as GPR writers.
[[nodiscard]] inline bool CaptureWritesDouble(const Instruction& instruction) {
    switch (instruction.Bits(0, 12)) {
    case 0x310:
        return instruction.Bits(75, 2) == 3U;
    case 0x228: case 0xa28:
    case 0x229: case 0x629:
    case 0x22b: case 0x62b: case 0xa2b:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] constexpr bool CaptureIsControlFlowOpcode(u32 opcode) noexcept {
    return opcode == 0x947 || opcode == 0x944 || opcode == 0x950 || opcode == 0x949 ||
           opcode == 0x958 || opcode == 0x94d || opcode == 0x95b || opcode == 0x95c ||
           opcode == 0x945 || opcode == 0x941 || opcode == 0x942 || opcode == 0x948 ||
           opcode == 0x348 || opcode == 0x918 || opcode == 0xf55 || opcode == 0xf56 ||
           opcode == 0x357 || opcode == 0x957;
}

[[nodiscard]] constexpr bool CaptureIsUniformWriterOpcode(u32 opcode) noexcept {
    switch (opcode) {
    case 0x882: case 0xc82:
    case 0xab9: case 0xabb:
    case 0x9c3:
    case 0x290: case 0x890:
    case 0x291: case 0x891:
    case 0x2a4: case 0x4a4: case 0x8a4:
    case 0x2a5: case 0x8a5:
    case 0x292: case 0x892:
    case 0x299: case 0x499: case 0x899:
    case 0x896:
    case 0x2bd: case 0x2be: case 0x2bf:
    case 0x287: case 0x887:
    case 0x883:
    case 0x886:
    case 0x3c2:
    case 0x3c4:
        return true;
    default:
        return false;
    }
}

[[nodiscard]] inline bool CaptureWritesUniform(const Instruction& instruction,
                                               u32 uniform_reg) {
    if (uniform_reg >= 63U || instruction.Bits(12, 4) == 15U) return false;
    const u32 opcode = instruction.Bits(0, 12);
    if (!CaptureIsUniformWriterOpcode(opcode)) return false;
    const u32 rd = instruction.Bits(16, 8);
    if (rd == uniform_reg) return true;
    const bool writes_pair =
        opcode == 0x2a5 || opcode == 0x8a5 ||
        ((opcode == 0xab9 || opcode == 0xabb) && instruction.Bits(73, 3) == 5U);
    return writes_pair && rd < 62U && rd + 1U == uniform_reg;
}

[[nodiscard]] inline bool CaptureWritesGpr(const Instruction& instruction, u32 reg) {
    if (reg >= 255U || instruction.Bits(12, 4) == 15U) return false;
    const u32 opcode = instruction.Bits(0, 12);
    if (CaptureIsControlFlowOpcode(opcode) || CaptureIsUniformWriterOpcode(opcode))
        return false;
    switch (opcode) {
    case 0x91a: case 0x992: case 0x9ab: case 0x9af: case 0xb1d:
    case 0x28c: case 0x88c: case 0x89c:
    case 0x20c: case 0x80c: case 0xa0c: case 0xc0c:
    case 0x20b: case 0x80b: case 0xa0b: case 0xc0b:
    case 0x234: case 0x434: case 0x634:
    case 0x81c: case 0x804: case 0x80d:
    case 0x386: case 0x986: case 0x387: case 0x983: case 0x987:
    case 0x388: case 0x984: case 0x988:
    case 0x322: case 0x324: case 0x924: case 0x927:
    case 0x99c: case 0xb9b:
    case 0xb9d:
    case 0xf8c:
    case 0xfae:
        return false;
    default:
        break;
    }
    const u32 rd = instruction.Bits(16, 8);
    if (rd == reg) return true;
    if (rd >= 254U) return false;
    if (opcode == 0x225 || opcode == 0x625 || opcode == 0x825 || opcode == 0x311 ||
        opcode == 0x805 || opcode == 0x34e || CaptureWritesDouble(instruction) ||
        (opcode == 0xb82 && instruction.Bits(73, 3) >= 5U)) {
        return reg == rd + 1U;
    }
    if (opcode == 0x381 || opcode == 0x981 || opcode == 0xb97 || opcode == 0xb60 ||
        opcode == 0xf60 || opcode == 0x361 || opcode == 0x364 || opcode == 0xb63 ||
        opcode == 0xf63 || opcode == 0xb66 || opcode == 0xf66 || opcode == 0x367 ||
        opcode == 0xb69 || opcode == 0xf69 || opcode == 0x36a || opcode == 0xb6c ||
        opcode == 0xf6c || opcode == 0xb6f || opcode == 0x370) {
        return reg >= rd && reg < rd + 4U;
    }
    return false;
}

[[nodiscard]] inline bool CaptureWritesPred(const Instruction& instruction, bool uniform,
                                            u32 pred) {
    if (pred >= 7U || instruction.Bits(12, 4) == 15U) return false;
    const u32 opcode = instruction.Bits(0, 12);
    if (uniform) {
        if (opcode == 0x28c || opcode == 0x88c || opcode == 0x89c) {
            return instruction.Bits(81, 3) == pred ||
                   (opcode != 0x89c && instruction.Bits(84, 3) == pred);
        }
        if (opcode == 0x292 || opcode == 0x892 || opcode == 0x886 || opcode == 0x290 ||
            opcode == 0x890 || opcode == 0x291 || opcode == 0x891) {
            return instruction.Bits(81, 3) == pred;
        }
        return false;
    }
    switch (opcode) {
    case 0x20c: case 0x80c: case 0xa0c: case 0xc0c:
    case 0x20b: case 0x80b: case 0xa0b: case 0xc0b:
    case 0x234: case 0x434: case 0x634:
    case 0x81c: case 0x80d:
    case 0x212: case 0x812: case 0xa12: case 0xc12:
    case 0x210: case 0x810: case 0xa10: case 0xc10:
    case 0x211: case 0x811: case 0xa11: case 0xc11:
    case 0x225: case 0x625: case 0x825: case 0x227: case 0x827: case 0xa27:
    case 0x806:
        return instruction.Bits(81, 3) == pred || instruction.Bits(84, 3) == pred;
    case 0x804:
        return (instruction.words[1] & (1U << pred)) != 0U;
    default:
        return false;
    }
}

// Recognises, for every self-relative BRX/BRXU, the selector sequence of the
// jump tables: a value clamped to [0, N-1], scaled by 4 and loaded from a
// constant bank (LDC for BRX, indexed ULDC for BRXU), then branched on. A
// branch that does not match is simply not tracked.
inline std::vector<CaptureIndirectBranch> TrackCaptureIndirectBranches(std::span<const Instruction> code) {
    std::vector<CaptureIndirectBranch> result;
    // A native NOP carries only scheduling control in word 3; LowerToMaxwell
    // accepts it on words 1 and 2 alone (case 0x918), and real captured NOPs
    // keep the standard control word (for example 0x000fea00).
    const auto canonical_nop = [](const Instruction& instruction) {
        return instruction.Bits(0, 12) == 0x918 && instruction.Bits(12, 4) == 7 &&
               !instruction.words[1] && !instruction.words[2];
    };
    const auto bra_target = [](const Instruction& instruction, u32 index) {
        u64 raw = (instruction.words[1] & ~3U) |
                  (u64{instruction.words[2] & 0x3ffffU} << 32);
        s64 relative = static_cast<s64>(raw << 14) >> 14;
        if ((instruction.words[2] & ~0x3ffffU) == 0x0b800000U)
            relative &= ~s64{3};
        return s64{index} * s64{sizeof(Instruction)} + s64{sizeof(Instruction)} +
               relative;
    };
    // The selector sequence is proven by backward def-use over the tracked
    // register: an instruction that writes a different register cannot change
    // the value, so unrelated work scheduled between the reviewed stages is
    // stepped over. The first write to the tracked register must still be the
    // reviewed producer; any other writer, and any control-flow instruction
    // other than a canonical NOP or the BRA cases below, fails closed.
    const auto control_stops_scan = [&](u32 index, u32 before) {
        const auto& instruction = code[index];
        if (!CaptureIsControlFlowOpcode(instruction.Bits(0, 12))) return false;
        if (canonical_nop(instruction)) return false;
        if (instruction.Bits(0, 12) == 0x947) {
            // A conditional BRA keeps its fallthrough edge into the next
            // instruction with unchanged registers. An unconditional BRA is
            // transparent only when it lands on the next scanned boundary.
            if (instruction.Bits(12, 4) != 7 ||
                bra_target(instruction, index) == s64{before} * s64{sizeof(Instruction)})
                return false;
        }
        return true;
    };
    // Register MOV forwarding accepts only the exact forms LowerToMaxwell
    // lowers (no source modifiers, no immediate or constant-buffer source).
    const auto gpr_move_source = [](const Instruction& instruction, u32& source) {
        if (instruction.Bits(0, 12) != 0x202 || instruction.Bits(12, 4) != 7 ||
            instruction.Bits(72, 4) != 15 || instruction.Bits(76, 16) != 0 ||
            instruction.Bits(40, 24) != 0)
            return false;
        source = instruction.Bits(32, 8);
        return source < 255;
    };
    const auto uniform_move_source = [](const Instruction& instruction, u32& source) {
        if (instruction.Bits(0, 12) != 0xc82 || instruction.Bits(12, 4) != 7 ||
            instruction.words[1] >= 63 || instruction.words[2] != 0x08000000U)
            return false;
        source = instruction.words[1];
        return true;
    };
    struct Producer {
        u32 index{};
        u32 reg{};
    };
    const auto find_gpr_producer = [&](u32 before_index, u32 reg)
        -> std::optional<Producer> {
        if (reg >= 255) return std::nullopt;
        for (u32 index = before_index; index-- > 0;) {
            const auto& instruction = code[index];
            if (!CaptureWritesGpr(instruction, reg)) {
                if (control_stops_scan(index, before_index)) return std::nullopt;
                continue;
            }
            u32 source = 0;
            if (gpr_move_source(instruction, source)) {
                reg = source;
                continue;
            }
            return Producer{.index = index, .reg = reg};
        }
        return std::nullopt;
    };
    const auto find_uniform_producer = [&](u32 before_index, u32 reg)
        -> std::optional<Producer> {
        if (reg >= 63) return std::nullopt;
        for (u32 index = before_index; index-- > 0;) {
            const auto& instruction = code[index];
            if (!CaptureWritesUniform(instruction, reg)) {
                if (control_stops_scan(index, before_index)) return std::nullopt;
                continue;
            }
            u32 source = 0;
            if (uniform_move_source(instruction, source)) {
                reg = source;
                continue;
            }
            return Producer{.index = index, .reg = reg};
        }
        return std::nullopt;
    };
    const auto find_pred_producer = [&](u32 before_index, bool uniform, u32 pred)
        -> std::optional<u32> {
        if (pred >= 7) return std::nullopt;
        for (u32 index = before_index; index-- > 0;) {
            if (CaptureWritesPred(code[index], uniform, pred)) return index;
            if (control_stops_scan(index, before_index)) return std::nullopt;
        }
        return std::nullopt;
    };
    // Canonical GPR selector: IMNMX bounds the index to [0, N-1]; an optional
    // SHF/IMAD/LEA scales the bounded index by four bytes for an indexed table
    // load. The same selector feeds BRX (direct LDC) and BRXU (R2UR -> ULDC).
    const auto gpr_selector_entries = [&](u32 before_index, u32 selector_register,
                                          bool require_scale) -> std::optional<u32> {
        if (selector_register >= 255) return std::nullopt;
        u32 bounded_register = selector_register;
        u32 bound_before = before_index;
        if (require_scale) {
            const auto scale = find_gpr_producer(bound_before, selector_register);
            if (!scale) return std::nullopt;
            const auto& instruction = code[scale->index];
            const bool shift_left_two =
                instruction.Bits(0, 12) == 0x819 && instruction.Bits(12, 4) == 7 &&
                instruction.Bits(16, 8) == scale->reg &&
                instruction.words[1] == 2 && instruction.words[2] == 0x000006ffU;
            const bool multiply_by_four =
                instruction.Bits(0, 12) == 0x824 && instruction.Bits(12, 4) == 7 &&
                instruction.Bits(16, 8) == scale->reg &&
                instruction.words[1] == 4 && instruction.Bits(64, 8) == 255 &&
                (instruction.words[2] & ~0x2ffU) == 0x078e0000U;
            const u32 scale_opcode = instruction.Bits(0, 12);
            const bool lea_shift_left_two =
                (scale_opcode == 0x211 || scale_opcode == 0x811) &&
                instruction.Bits(12, 4) == 7 &&
                instruction.Bits(16, 8) == scale->reg &&
                !instruction.Bits(80, 1) && instruction.Bits(75, 5) == 2 &&
                !instruction.Bits(72, 1) && !instruction.Bits(74, 1) &&
                instruction.Bits(81, 3) == 7 &&
                ((scale_opcode == 0x211 && instruction.Bits(32, 8) == 255 &&
                  !instruction.Bits(62, 1)) ||
                 (scale_opcode == 0x811 && instruction.words[1] == 0));
            if (!shift_left_two && !multiply_by_four && !lea_shift_left_two)
                return std::nullopt;
            bounded_register = instruction.Bits(24, 8);
            if (bounded_register >= 255) return std::nullopt;
            bound_before = scale->index;
        }
        const auto bound = find_gpr_producer(bound_before, bounded_register);
        if (!bound) return std::nullopt;
        const auto& instruction = code[bound->index];
        if (instruction.Bits(0, 12) == 0x817 && instruction.Bits(12, 4) == 7 &&
            instruction.Bits(16, 8) == bound->reg &&
            instruction.words[1] <= 15 && instruction.words[2] == 0x03800000U) {
            return instruction.words[1] + 1;
        }
        // Canonical select clamp (ISETP + SEL): the same bound idiom
        // LowerToMaxwell recognizes.
        if (instruction.Bits(0, 12) == 0x807 && instruction.Bits(12, 4) == 7 &&
            instruction.Bits(16, 8) == bound->reg &&
            (instruction.words[1] >> 31) == 0 && instruction.words[1] <= 15) {
            const u32 condition = instruction.Bits(87, 3);
            const bool negated = instruction.Bits(90, 1) != 0;
            const auto cmp_index = find_pred_producer(bound->index, false, condition);
            if (!cmp_index) return std::nullopt;
            const auto& cmp = code[*cmp_index];
            if (cmp.Bits(0, 12) == 0x80c && cmp.Bits(12, 4) == 7 &&
                cmp.Bits(24, 8) == instruction.Bits(24, 8) &&
                !cmp.Bits(73, 1) && cmp.Bits(87, 4) == 7U && !cmp.Bits(72, 1)) {
                const u32 cmp_op = cmp.Bits(76, 3);
                const bool normal_match =
                    (cmp.Bits(81, 3) == condition && !negated) ||
                    (cmp.Bits(84, 3) == condition && negated);
                const bool inverted_match =
                    (cmp.Bits(81, 3) == condition && negated) ||
                    (cmp.Bits(84, 3) == condition && !negated);
                const bool valid_lt =
                    (cmp_op == 1U || cmp_op == 3U) && normal_match;
                const bool valid_ge =
                    (cmp_op == 4U || cmp_op == 6U) && inverted_match;
                if (valid_lt || valid_ge) {
                    const u32 max_val = cmp.words[1];
                    const u32 sel_val = instruction.words[1];
                    const u32 entries =
                        (cmp_op == 1U && sel_val + 1U <= max_val)
                            ? max_val : (sel_val + 1U);
                    if (entries >= 1 && entries <= 16) return entries;
                }
            }
        }
        return std::nullopt;
    };
    // Canonical uniform clamp: UISETP + USEL with the same source and bound,
    // the unsigned-min idiom LowerToMaxwell also recognizes. The clamp gives
    // N = bound + 1 table entries.
    const auto uniform_selector_entries = [&](u32 before_index,
                                             u32 bounded_uniform) -> std::optional<u32> {
        if (bounded_uniform >= 63) return std::nullopt;
        const auto select = find_uniform_producer(before_index, bounded_uniform);
        if (!select) return std::nullopt;
        const auto& instruction = code[select->index];
        if (instruction.Bits(0, 12) != 0x887 || instruction.Bits(12, 4) != 7 ||
            instruction.Bits(16, 8) != select->reg ||
            instruction.Bits(24, 8) >= 63 || instruction.words[1] > 15)
            return std::nullopt;
        const u32 condition = instruction.Bits(87, 3);
        const bool negated = instruction.Bits(90, 1) != 0;
        const auto cmp_index = find_pred_producer(select->index, true, condition);
        if (!cmp_index) return std::nullopt;
        const auto& cmp = code[*cmp_index];
        if (cmp.Bits(0, 12) == 0x88c && cmp.Bits(12, 4) == 7 &&
            cmp.Bits(24, 8) == instruction.Bits(24, 8) &&
            !cmp.Bits(73, 1) && cmp.Bits(87, 4) == 7U && !cmp.Bits(72, 1)) {
            const u32 cmp_op = cmp.Bits(76, 3);
            const bool normal_match =
                (cmp.Bits(81, 3) == condition && !negated) ||
                (cmp.Bits(84, 3) == condition && negated);
            const bool inverted_match =
                (cmp.Bits(81, 3) == condition && negated) ||
                (cmp.Bits(84, 3) == condition && !negated);
            const bool valid_lt =
                (cmp_op == 1U || cmp_op == 3U) && normal_match;
            const bool valid_ge =
                (cmp_op == 4U || cmp_op == 6U) && inverted_match;
            if (valid_lt || valid_ge) {
                const u32 max_val = cmp.words[1];
                const u32 sel_val = instruction.words[1];
                const u32 entries =
                    (cmp_op == 1U && sel_val + 1U <= max_val)
                        ? max_val : (sel_val + 1U);
                if (entries >= 1 && entries <= 16) return entries;
            }
        }
        return std::nullopt;
    };
    // Resolve the uniform byte index of an indexed ULDC. It is written either
    // by R2UR (GPR clamp + scale) or by a uniform shift/multiply x4 whose
    // source is a bounded GPR or uniform selector.
    const auto uniform_index_entries = [&](u32 before_index, u32 index_uniform)
        -> std::optional<u32> {
        if (index_uniform >= 63) return std::nullopt;
        const auto index = find_uniform_producer(before_index, index_uniform);
        if (!index) return std::nullopt;
        const auto& instruction = code[index->index];
        if (instruction.Bits(12, 4) != 7) return std::nullopt;
        const u32 opcode = instruction.Bits(0, 12);
        if (opcode == 0x3c2 && instruction.Bits(16, 8) == index->reg) {
            if (instruction.Bits(24, 8) >= 255 || instruction.words[1] ||
                instruction.words[2] != 0x000e0000U)
                return std::nullopt;
            return gpr_selector_entries(index->index, instruction.Bits(24, 8), true);
        }
        if ((opcode == 0x899 || opcode == 0x8a4 || opcode == 0x291 || opcode == 0x891) &&
            instruction.Bits(16, 8) == index->reg) {
            const u32 scale_source = instruction.Bits(24, 8);
            const bool shift_left_two =
                opcode == 0x899 && scale_source < 63 &&
                instruction.words[1] == 2 && instruction.words[2] == 0x0800063fU;
            const bool multiply_by_four =
                opcode == 0x8a4 && scale_source < 63 &&
                instruction.words[1] == 4 && instruction.Bits(64, 8) == 63 &&
                (instruction.words[2] & ~0x080002ffU) == 0x078e0000U;
            const bool lea_shift_left_two =
                (opcode == 0x291 || opcode == 0x891) && scale_source < 63 &&
                !instruction.Bits(80, 1) && instruction.Bits(75, 5) == 2 &&
                ((opcode == 0x291 && instruction.Bits(32, 8) == 63) ||
                 (opcode == 0x891 && instruction.words[1] == 0));
            if (!shift_left_two && !multiply_by_four && !lea_shift_left_two)
                return std::nullopt;
            const auto producer = find_uniform_producer(index->index, scale_source);
            if (!producer) return std::nullopt;
            const auto& producer_insn = code[producer->index];
            if (producer_insn.Bits(12, 4) != 7) return std::nullopt;
            const u32 producer_opcode = producer_insn.Bits(0, 12);
            if (producer_opcode == 0x3c2 && producer_insn.Bits(16, 8) == producer->reg) {
                if (producer_insn.Bits(24, 8) >= 255 || producer_insn.words[1] ||
                    producer_insn.words[2] != 0x000e0000U)
                    return std::nullopt;
                return gpr_selector_entries(producer->index,
                                            producer_insn.Bits(24, 8), false);
            }
            if (producer_opcode == 0x887 && producer_insn.Bits(16, 8) == producer->reg) {
                if (producer_insn.Bits(24, 8) >= 63 || producer_insn.words[1] > 15 ||
                    producer_insn.words[2] != 0x08000000U)
                    return std::nullopt;
                return uniform_selector_entries(index->index, producer->reg);
            }
            return std::nullopt;
        }
        return std::nullopt;
    };
    for (u32 branch_index = 0; branch_index < code.size(); ++branch_index) {
        const auto& branch = code[branch_index];
        const u32 branch_opcode = branch.Bits(0, 12);
        if (branch_opcode != 0x949 && branch_opcode != 0x958)
            continue;
        const bool uniform_branch = branch_opcode == 0x958;
        const s64 pc_base =
            s64{branch_index} * s64{sizeof(Instruction)} + s64{sizeof(Instruction)} +
            CaptureRelativeOffset48(branch);
        if (branch.Bits(12, 4) != 7 ||
            (branch.words[2] & ~0x3ffffU) !=
                (uniform_branch ? 0x0b800000U : 0x03800000U) ||
            (pc_base != 0 && pc_base != -s64{0x80}))
            continue;
        const u32 branch_source = branch.Bits(24, 8);
        if (uniform_branch) {
            if (branch_source >= 63) continue;
            const auto load_producer = find_uniform_producer(branch_index, branch_source);
            if (!load_producer) continue;
            const auto& load = code[load_producer->index];
            if (load.Bits(0, 12) != 0xabb || load.Bits(12, 4) != 7 ||
                load.Bits(16, 8) != load_producer->reg ||
                load.words[2] != 0x08000800U ||
                (load.words[1] & ~((0x1fU << 22) | (0xffffU << 6))) ||
                ((load.words[1] >> 6) & 3U) || load.Bits(24, 8) >= 63)
                continue;
            const auto entries =
                uniform_index_entries(load_producer->index, load.Bits(24, 8));
            if (!entries) continue;
            const u32 bank = (load.words[1] >> 22) & 0x1f;
            const u32 offset = (load.words[1] >> 6) & 0xffff;
            if (!TrackedIndirectTableInBounds(bank, offset, *entries)) continue;
            result.push_back({.index = branch_index,
                              .cbuf_index = bank,
                              .cbuf_offset = offset,
                              .entries = *entries,
                              .pc_base = pc_base});
            continue;
        }
        const auto load_producer = find_gpr_producer(branch_index, branch_source);
        if (!load_producer) continue;
        const auto& load = code[load_producer->index];
        if (load.Bits(0, 12) != 0xb82 || load.Bits(12, 4) != 7 ||
            load.Bits(16, 8) != load_producer->reg || load.words[2] != 0x00000800 ||
            (load.words[1] & ~((0x1fU << 22) | (0xffffU << 6))) ||
            ((load.words[1] >> 6) & 3))
            continue;
        const auto entries =
            gpr_selector_entries(load_producer->index, load.Bits(24, 8), true);
        if (!entries) continue;
        const u32 bank = (load.words[1] >> 22) & 0x1f;
        const u32 offset = (load.words[1] >> 6) & 0xffff;
        if (!TrackedIndirectTableInBounds(bank, offset, *entries)) continue;
        result.push_back({.index = branch_index,
                          .cbuf_index = bank,
                          .cbuf_offset = offset,
                          .entries = *entries,
                          .pc_base = pc_base});
    }
    return result;
}

// Reads the table of every tracked BRX in `native`, extends `native` (already captured through its first
// terminating EXIT) through the furthest in-range target and returns the per-BRX target indices.
// Table values are offsets from the program base: they include the `header_size` bytes before instruction 0.
// A non-zero entry below `header_size` can only be an offset from instruction 0, which selects that convention
// instead. When there is no table, every target is already inside the capture, or the tail cannot be read to a
// terminating EXIT, `native` and `capture` are left untouched, so shaders that capture correctly today are
// not affected.
template <typename ReadInstruction, typename ReadCbuf>
CaptureIndirectResult ResolveCaptureIndirectBranches(std::vector<Instruction>& native, ProgramCaptureState& capture,
                                                     u32 header_size, ReadInstruction&& read_instruction,
                                                     ReadCbuf&& read_cbuf) {
    const auto read_tables = [&] {
        std::vector<CaptureIndirectTable> tables;
        for (const auto& branch : TrackCaptureIndirectBranches(native)) {
            auto& table = tables.emplace_back();
            table.branch = branch.index;
            table.cbuf_index = branch.cbuf_index;
            table.cbuf_offset = branch.cbuf_offset;
            for (u32 entry = 0; entry < branch.entries; ++entry)
                table.values.push_back(read_cbuf(branch.cbuf_index, branch.cbuf_offset + entry * 4));
        }
        return tables;
    };
    CaptureIndirectResult result;
    result.tables = read_tables();
    if (result.tables.empty())
        return result;
    result.base = header_size;
    for (const auto& table : result.tables)
        for (const u32 value : table.values)
            if (value && value < header_size)
                result.base = 0;
    const auto entry_index = [&](u32 value) -> std::optional<u32> {
        if (!value || value < result.base || (value - result.base) % sizeof(Instruction))
            return {};
        const u32 index = (value - result.base) / sizeof(Instruction);
        if (index >= ProgramCaptureState::MaximumInstructions)
            return {};
        return index;
    };
    u32 furthest = 0;
    for (const auto& table : result.tables)
        for (const u32 value : table.values)
            if (const auto index = entry_index(value))
                furthest = std::max(furthest, *index);
    if (furthest >= native.size()) {
        const auto saved_native = native;
        const auto saved_capture = capture;
        bool complete = false;
        for (u32 index = static_cast<u32>(native.size()); index < ProgramCaptureState::MaximumInstructions;
             ++index) {
            const std::optional<Instruction> instruction = read_instruction(index);
            if (!instruction)
                break;
            native.push_back(*instruction);
            const auto status = capture.Observe(*instruction, index);
            if (status == ProgramCaptureState::Result::InvalidTarget)
                break;
            if (status == ProgramCaptureState::Result::Complete && native.size() > furthest) {
                complete = true;
                break;
            }
        }
        if (complete) {
            result.extended = true;
            result.tables = read_tables();
        } else {
            native = saved_native;
            capture = saved_capture;
        }
    }
    for (auto& table : result.tables) {
        for (const u32 value : table.values)
            if (const auto index = entry_index(value); index && *index < native.size())
                table.targets.push_back(*index);
        std::ranges::sort(table.targets);
        table.targets.erase(std::unique(table.targets.begin(), table.targets.end()), table.targets.end());
    }
    return result;
}
// Native branch-table words and Maxwell instruction addresses are different
// coordinate systems. In particular, a 16-byte Ampere instruction can lower
// to multiple 8-byte Maxwell words plus scheduling slots. A raw CBUF address
// must never be injected into Maxwell CFG or used for native BRX execution.
enum class CaptureIndirectValueOrigin {
    NativeCode,       // first 128-bit instruction is offset zero
    GraphicsHeader,   // values include the 0x80-byte native graphics SPH
};

struct CaptureTranslatedIndirectEntry {
    u32 raw_value{};
    u32 native_code_offset{};
    u32 maxwell_byte_offset{};
};
struct CaptureTranslatedIndirectTable {
    u32 branch{};
    u32 cbuf_index{};
    u32 cbuf_offset{};
    std::vector<CaptureTranslatedIndirectEntry> entries;
};

// First failing predicate of TranslateCaptureIndirectTargets, for bounded
// diagnostics only. Never admits or rewrites a branch table by itself.
struct CaptureIndirectTranslateDiagnostic {
    const char* check{"none"};
    u32 branch{~0U};
    u32 cbuf_index{};
    u32 cbuf_offset{};
    u32 entry{~0U};
    u32 value{};
    u32 native_offset{};
    u32 maxwell_offset{~0U};
};

// Resolve *every* entry using the actual lowered-program map. Reject a
// mixed-origin, unmapped, misaligned, or beyond-capture target as a whole;
// do not publish a partially remapped branch table. Zero is a valid target
// only for the code-relative convention. This metadata alone cannot enable
// BRX: shader-visible LDC results must also be rewritten or compared against
// the original native values before a translated branch can execute.
[[nodiscard]] inline std::optional<std::vector<CaptureTranslatedIndirectTable>>
TranslateCaptureIndirectTargets(const CaptureIndirectResult& capture,
                                const MaxwellShaderImage& image,
                                CaptureIndirectValueOrigin origin,
                                u32 graphics_header_bytes = 0x80,
                                CaptureIndirectTranslateDiagnostic* diagnostic = nullptr) {
    const auto fail = [&](const char* check, u32 branch = ~0U,
                          u32 cbuf_index = 0, u32 cbuf_offset = 0,
                          u32 entry = ~0U, u32 value = 0,
                          u32 native_offset = 0, u32 maxwell_offset = ~0U)
        -> std::optional<std::vector<CaptureTranslatedIndirectTable>> {
        if (diagnostic) {
            diagnostic->check = check;
            diagnostic->branch = branch;
            diagnostic->cbuf_index = cbuf_index;
            diagnostic->cbuf_offset = cbuf_offset;
            diagnostic->entry = entry;
            diagnostic->value = value;
            diagnostic->native_offset = native_offset;
            diagnostic->maxwell_offset = maxwell_offset;
        }
        return std::nullopt;
    };
    if (diagnostic) *diagnostic = {};
    if (!image.ValidForCompiler()) return fail("image");
    if (capture.tables.empty()) return fail("no-tables");
    if (origin == CaptureIndirectValueOrigin::GraphicsHeader &&
        graphics_header_bytes != 0x80)
        return fail("graphics-header");
    const u32 origin_bytes =
        origin == CaptureIndirectValueOrigin::GraphicsHeader
            ? graphics_header_bytes : 0;
    std::vector<CaptureTranslatedIndirectTable> result;
    result.reserve(capture.tables.size());
    for (const auto& table : capture.tables) {
        const u32 count = static_cast<u32>(table.values.size());
        if (!TrackedIndirectTableInBounds(table.cbuf_index, table.cbuf_offset,
                                          count))
            return fail("table-bounds", table.branch, table.cbuf_index,
                        table.cbuf_offset);
        if (table.branch >= image.consumed_native_bytes / sizeof(Instruction))
            return fail("branch-range", table.branch, table.cbuf_index,
                        table.cbuf_offset);
        if (std::any_of(result.begin(), result.end(),
                        [&](const auto& prior) { return prior.branch == table.branch; }))
            return fail("duplicate-table", table.branch, table.cbuf_index,
                        table.cbuf_offset);
        auto& mapped = result.emplace_back();
        mapped.branch = table.branch;
        mapped.cbuf_index = table.cbuf_index;
        mapped.cbuf_offset = table.cbuf_offset;
        for (std::size_t entry = 0; entry < table.values.size(); ++entry) {
            const u32 value = table.values[entry];
            if (value < origin_bytes)
                return fail("value-below-origin", table.branch,
                            table.cbuf_index, table.cbuf_offset,
                            static_cast<u32>(entry), value);
            if ((value - origin_bytes) % sizeof(Instruction))
                return fail("value-misaligned", table.branch,
                            table.cbuf_index, table.cbuf_offset,
                            static_cast<u32>(entry), value, value - origin_bytes);
            const u32 native_offset = value - origin_bytes;
            if (native_offset >= image.consumed_native_bytes)
                return fail("target-beyond-consumed", table.branch,
                            table.cbuf_index, table.cbuf_offset,
                            static_cast<u32>(entry), value, native_offset);
            const auto maxwell = image.TranslateNativeAddress(native_offset);
            if (!maxwell)
                return fail("target-unmapped", table.branch,
                            table.cbuf_index, table.cbuf_offset,
                            static_cast<u32>(entry), value, native_offset);
            // Some native instructions produce no Maxwell words. Two
            // distinct native PCs mapping to one emitted instruction would
            // make a computed jump skip source-level effects or enter the
            // wrong basic block. Never publish that ambiguous branch map.
            for (const auto& prior_table : result)
                for (const auto& prior : prior_table.entries)
                    if (prior.native_code_offset != native_offset &&
                        prior.maxwell_byte_offset == *maxwell)
                        return fail("duplicate-maxwell", table.branch,
                                    table.cbuf_index, table.cbuf_offset,
                                    static_cast<u32>(entry), value,
                                    native_offset, *maxwell);
            mapped.entries.push_back({value, native_offset, *maxwell});
        }
    }
    if (diagnostic) diagnostic->check = "ok";
    return result;
}

// First failure recorded by the strict indirect-branch resolver/planner.
// Diagnostic only: each call still returns nullopt exactly as before.
enum class IndirectBranchRejectKind : u8 {
    None,
    SourceShape,
    BranchCount,
    PcBase,
    TableBounds,
    CbufMissing,
    ValueBelowOrigin,
    ValueMisaligned,
    TargetOutOfCapture,
    TailUnmapped,
    TailUntrackedBranch,
    TailInvalidBranch,
    TailNoTerminator,
    CbufChanged,
    Exception,
    PlanShape,
    MotifMismatch,
    PlanMismatch,
};
struct IndirectBranchRejection {
    IndirectBranchRejectKind kind{IndirectBranchRejectKind::None};
    u32 branch{~0U};
    u32 branches{};
    u32 bank{};
    u32 offset{};
    u32 entry{~0U};
    u32 value{};
    u32 target{~0U};
};

// Strict capture of recognized native jump tables. Unlike the legacy
// advisory resolver, this API never ignores a missing/unaligned target, never
// guesses whether table entries include the SPH, and never keeps a partially
// extended instruction stream after a fault. The caller supplies *verified*
// CBUF reads, not raw GPU addresses. Still a source-capture primitive: the
// compiled shader cannot execute BRX until shader-visible targets are lowered.
template <typename ReadInstruction, typename ReadCbuf>
[[nodiscard]] std::optional<CaptureIndirectResult> ResolveCaptureIndirectBranchesChecked(
    std::vector<Instruction>& native, ProgramCaptureState& state,
    CaptureIndirectValueOrigin origin,
    ReadInstruction&& read_instruction, ReadCbuf&& read_cbuf,
    IndirectBranchRejection* rejection = nullptr) {
    constexpr u32 MaximumCaptured = ProgramCaptureState::MaximumInstructions;
    const auto record = [&](IndirectBranchRejectKind kind, u32 branch = ~0U,
                            u32 branches = 0, u32 bank = 0, u32 offset = 0,
                            u32 entry = ~0U, u32 value = 0, u32 target = ~0U) {
        if (!rejection) return;
        rejection->kind = kind;
        rejection->branch = branch;
        rejection->branches = branches;
        rejection->bank = bank;
        rejection->offset = offset;
        rejection->entry = entry;
        rejection->value = value;
        rejection->target = target;
    };
    if (native.empty() || native.size() > MaximumCaptured) {
        record(IndirectBranchRejectKind::SourceShape);
        return std::nullopt;
    }
    const auto branches = TrackCaptureIndirectBranches(native);
    u32 indirect_count{};
    for (const auto& instruction : native) {
        const u32 opcode = instruction.Bits(0, 12);
        if (opcode == 0x949 || opcode == 0x958) ++indirect_count;
    }
    if (!indirect_count || indirect_count != branches.size() ||
        branches.size() > 32) {
        record(IndirectBranchRejectKind::BranchCount, ~0U,
               static_cast<u32>(branches.size()));
        return std::nullopt;
    }
    const u32 origin_bytes =
        origin == CaptureIndirectValueOrigin::GraphicsHeader ? 0x80U : 0U;
    const s64 expected_pc_base = -static_cast<s64>(origin_bytes);
    for (const auto& branch : branches) {
        if (branch.pc_base != expected_pc_base) {
            record(IndirectBranchRejectKind::PcBase, branch.index,
                   static_cast<u32>(branches.size()), branch.cbuf_index,
                   branch.cbuf_offset);
            return std::nullopt;
        }
    }
    const std::size_t initial_size = native.size();
    const auto initial_state = state;
    const auto rollback = [&]() -> std::optional<CaptureIndirectResult> {
        native.resize(initial_size);
        state = initial_state;
        return std::nullopt;
    };
    const auto fail = [&](IndirectBranchRejectKind kind, u32 branch = ~0U,
                          u32 bank = 0, u32 offset = 0, u32 entry = ~0U,
                          u32 value = 0, u32 target = ~0U)
        -> std::optional<CaptureIndirectResult> {
        record(kind, branch, static_cast<u32>(branches.size()), bank, offset,
               entry, value, target);
        return rollback();
    };
    CaptureIndirectResult result;
    result.base = origin_bytes;
    u32 furthest{};
    try {
        for (const auto& branch : branches) {
            if (!TrackedIndirectTableInBounds(branch.cbuf_index,
                                              branch.cbuf_offset,
                                              branch.entries))
                return fail(IndirectBranchRejectKind::TableBounds,
                            branch.index, branch.cbuf_index,
                            branch.cbuf_offset);
            auto& table = result.tables.emplace_back();
            table.branch = branch.index;
            table.cbuf_index = branch.cbuf_index;
            table.cbuf_offset = branch.cbuf_offset;
            for (u32 i = 0; i < branch.entries; ++i) {
                const auto maybe_word =
                    read_cbuf(branch.cbuf_index, branch.cbuf_offset + i * 4);
                if (!maybe_word)
                    return fail(IndirectBranchRejectKind::CbufMissing,
                                branch.index, branch.cbuf_index,
                                branch.cbuf_offset, i);
                if (*maybe_word < origin_bytes)
                    return fail(IndirectBranchRejectKind::ValueBelowOrigin,
                                branch.index, branch.cbuf_index,
                                branch.cbuf_offset, i, *maybe_word);
                if ((*maybe_word - origin_bytes) % sizeof(Instruction))
                    return fail(IndirectBranchRejectKind::ValueMisaligned,
                                branch.index, branch.cbuf_index,
                                branch.cbuf_offset, i, *maybe_word);
                const u32 index = (*maybe_word - origin_bytes) / sizeof(Instruction);
                if (index >= MaximumCaptured)
                    return fail(IndirectBranchRejectKind::TargetOutOfCapture,
                                branch.index, branch.cbuf_index,
                                branch.cbuf_offset, i, *maybe_word, index);
                furthest = (std::max)(furthest, index);
                table.values.push_back(*maybe_word);
                table.targets.push_back(index);
            }
            std::ranges::sort(table.targets);
            table.targets.erase(
                std::unique(table.targets.begin(), table.targets.end()),
                table.targets.end());
        }
        // Read only through a subsequent validated terminator, *not* to
        // arbitrary unmapped shader pages. Do not treat an earlier EXIT as
        // final if a recognized BRX can reach a later basic block.
        if (furthest >= native.size()) {
            bool terminated = false;
            for (u32 index = static_cast<u32>(native.size());
                 index < MaximumCaptured; ++index) {
                const auto instruction = read_instruction(index);
                if (!instruction)
                    return fail(IndirectBranchRejectKind::TailUnmapped, ~0U,
                                0, 0, ~0U, 0, index);
                // A new indirect branch beyond the first EXIT needs its
                // own resolved table. Never validate a tail containing an
                // untracked native BRX or BRXU.
                if (instruction->Bits(0, 12) == 0x949 ||
                    instruction->Bits(0, 12) == 0x958)
                    return fail(IndirectBranchRejectKind::TailUntrackedBranch,
                                ~0U, 0, 0, ~0U, instruction->words[0], index);
                native.push_back(*instruction);
                const auto observed = state.Observe(*instruction, index);
                if (observed == ProgramCaptureState::Result::InvalidTarget)
                    return fail(IndirectBranchRejectKind::TailInvalidBranch,
                                ~0U, 0, 0, ~0U, instruction->words[0], index);
                if (observed == ProgramCaptureState::Result::Complete &&
                    index >= furthest) {
                    terminated = true;
                    break;
                }
            }
            if (!terminated)
                return fail(IndirectBranchRejectKind::TailNoTerminator, ~0U,
                            0, 0, ~0U, 0, furthest);
            result.extended = true;
        }
        // The CBUF table may be concurrently changed between the first
        // target read and the shader capture. Never bind a stale CFG map.
        for (const auto& table : result.tables)
            for (u32 i = 0; i < table.values.size(); ++i) {
                const auto live =
                    read_cbuf(table.cbuf_index, table.cbuf_offset + i * 4);
                if (!live)
                    return fail(IndirectBranchRejectKind::CbufMissing,
                                table.branch, table.cbuf_index,
                                table.cbuf_offset, i);
                if (*live != table.values[i])
                    return fail(IndirectBranchRejectKind::CbufChanged,
                                table.branch, table.cbuf_index,
                                table.cbuf_offset, i, *live);
            }
    } catch (const std::exception&) {
        return fail(IndirectBranchRejectKind::Exception);
    }
    return result;
}

// Convert a *verified* immutable CBUF snapshot into the precise dispatch
// contract consumed by LowerToMaxwell. No guessing of SPH inclusion and no
// fallback to the legacy BRX/JMX instruction, whose Maxwell CFG would see
// unconverted native PCs. The caller must still bind a current shader/CBUF
// memory snapshot to the GPU execution epoch.
[[nodiscard]] inline std::optional<std::vector<NativeIndirectBranchPlan>>
MakeNativeIndirectBranchPlans(const CaptureIndirectResult& capture,
                              std::span<const Instruction> native,
                              IndirectBranchRejection* rejection = nullptr) {
    const auto record = [&](IndirectBranchRejectKind kind, u32 branch = ~0U,
                            u32 bank = 0, u32 offset = 0, u32 entry = ~0U,
                            u32 value = 0, u32 target = ~0U) {
        if (!rejection) return;
        rejection->kind = kind;
        rejection->branch = branch;
        rejection->branches = static_cast<u32>(capture.tables.size());
        rejection->bank = bank;
        rejection->offset = offset;
        rejection->entry = entry;
        rejection->value = value;
        rejection->target = target;
    };
    if (native.empty() ||
        native.size() > ProgramCaptureState::MaximumInstructions ||
        capture.tables.empty() || capture.tables.size() > 32 ||
        (capture.base != 0 && capture.base != 0x80U)) {
        record(IndirectBranchRejectKind::PlanShape);
        return std::nullopt;
    }
    const auto motifs = TrackCaptureIndirectBranches(native);
    if (motifs.size() != capture.tables.size()) {
        record(IndirectBranchRejectKind::MotifMismatch);
        return std::nullopt;
    }
    u32 branch_count{};
    for (const auto& inst : native) {
        const u32 opcode = inst.Bits(0, 12);
        if (opcode == 0x949 || opcode == 0x958) ++branch_count;
    }
    if (branch_count != capture.tables.size()) {
        record(IndirectBranchRejectKind::MotifMismatch);
        return std::nullopt;
    }
    std::vector<NativeIndirectBranchPlan> plans;
    plans.reserve(capture.tables.size());
    for (const auto& table : capture.tables) {
        const auto motif = std::ranges::find_if(motifs, [&](const auto& entry) {
            return entry.index == table.branch;
        });
        const s64 expected_pc_base =
            capture.base == 0x80U ? -s64{0x80} : 0;
        const bool duplicate = std::ranges::any_of(plans, [&](const auto& plan) {
            return plan.branch_instruction_index == table.branch;
        });
        if (motif == motifs.end() || table.values.size() != motif->entries ||
            table.cbuf_index != motif->cbuf_index ||
            table.cbuf_offset != motif->cbuf_offset ||
            motif->pc_base != expected_pc_base || duplicate) {
            record(IndirectBranchRejectKind::PlanMismatch, table.branch,
                   table.cbuf_index, table.cbuf_offset);
            return std::nullopt;
        }
        auto& plan = plans.emplace_back();
        plan.branch_instruction_index = table.branch;
        plan.raw_pc_base = capture.base;
        for (std::size_t entry = 0; entry < table.values.size(); ++entry) {
            const u32 value = table.values[entry];
            if (value < capture.base) {
                record(IndirectBranchRejectKind::ValueBelowOrigin, table.branch,
                       table.cbuf_index, table.cbuf_offset,
                       static_cast<u32>(entry), value);
                return std::nullopt;
            }
            if ((value - capture.base) % sizeof(Instruction)) {
                record(IndirectBranchRejectKind::ValueMisaligned, table.branch,
                       table.cbuf_index, table.cbuf_offset,
                       static_cast<u32>(entry), value);
                return std::nullopt;
            }
            const u32 target = (value - capture.base) / sizeof(Instruction);
            if (target >= native.size()) {
                record(IndirectBranchRejectKind::TargetOutOfCapture,
                       table.branch, table.cbuf_index, table.cbuf_offset,
                       static_cast<u32>(entry), value, target);
                return std::nullopt;
            }
            plan.targets.push_back({value,target});
        }
    }
    return plans;
}

} // namespace Shader::Ampere
