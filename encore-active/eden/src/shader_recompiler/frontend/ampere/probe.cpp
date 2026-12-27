// SPDX-License-Identifier: GPL-3.0-or-later
#include "shader_recompiler/frontend/ampere/probe.h"

#include <array>
#include <bit>
#include <cstring>
#include "shader_recompiler/frontend/ampere/ampere_isa_table.h"

namespace Shader::Ampere {
namespace {
constexpr std::size_t MaxInstructions = 65536;
struct OpcodeIndex {
    std::array<const IsaRow*, 4096> slots{};
    constexpr OpcodeIndex() {
        for (const auto& entry : ISA_ROWS) slots[entry.op12] = &entry.row;
    }
};
constexpr OpcodeIndex Opcodes{};
// The generated NAK table lacks three geometry-prologue opcodes. Admit only
// their documented fields here, so unknown modes still fail before lowering.
constexpr IsaRow StaticLepc{"LEPC/verified", {0x00ffffffU, 0U, 0U, 0xfffffe00U}};
constexpr IsaRow StaticAtExit{"BMOV.ATEXIT/verified", {0x0000ffffU, 0U, 0U, 0xfffffe00U}};
constexpr IsaRow ClearAtExit{"BMOV.ATEXIT.ZERO/verified", {0x0000ffffU, 0U, 0U, 0xfffffe00U}};
// The imported ISA table lacks SURED 0x59f. Accept only the captured
// direct-descriptor mode; the lowerer separately checks dimensions and
// all semantic fields before it can enter the Maxwell image pipeline.
constexpr IsaRow VerifiedSured{"SURED.ADD/verified",
    {0xff00ffffU, 0xe7ffffffU, 0x0010e000U, 0xfffffe00U}};
/* Generic Lichii nx2 encodings absent from the generated NAK table.
 * The lowerer remains the independent semantic and resource admission gate. */
// CSMTEST is admitted to operand decoding only. The lowerer may discard it
// exclusively when both predicate destinations are PT (no observable write).
// Other forms remain unsupported until shading-mode state is authenticated.
constexpr IsaRow ReviewedCsmtest{"CSMTEST/predicate-only",
    {0x0000ffffU, 0U, 0x07fe0000U, 0xfffffe00U}};
 // NAK's SM70 rows cover only 16 of the 24 immediate offset bits in the
 // NS2 Task/Mesh stage buffer encodings. The semantic decoder validates
 // all region, width, output and skew fields before the IR can use them.
// NAK marks AST's unused destination byte as unknown. Observed native
// AST encodings set that byte to RZ (0xff); the lowerer explicitly limits
// it to the old zero value or RZ before any guest attribute write.
constexpr IsaRow ReviewedPhysicalAst{"AST/physical-or-direct",
    {0xffffffffU, 0x0003ffffU, 0x00003cffU, 0xfffffe00U}};
constexpr IsaRow ReviewedIsbeRead{"ISBERD/task-mesh", 
    {0xffffffffU, 0xffffff00U, 0x0000f800U, 0xfffffe00U}};
constexpr IsaRow ReviewedIsbeWrite{"ISBEWR/task-mesh",
    {0xff00ffffU, 0xffffffffU, 0x0000f800U, 0xfffffe00U}};
constexpr IsaRow ReviewedF2IP{"F2IP.U8/ported", {0xffffffffU, 0x000000ffU, 0x0000c4ffU, 0xfffffe00U}};
constexpr IsaRow ReviewedSustByte{"SUST.BYTE/ported", {0xffffffffU, 0xffffffffU, 0x0010a900U, 0xfffffe00U}};
constexpr IsaRow ReviewedTmmlUniform{"TMML.ULOD/ported", {0xffffffffU, 0xffffffffU, 0x0c000fffU, 0xfffffe00U}};
constexpr IsaRow ReviewedTxdUniform{"TXD.UGRAD/ported", {0xffffffffU, 0xffffffffU, 0x0c1e0fffU, 0xfffffe00U}};
// NAK lacks the uniform indexed interpolation form. The lowerer validates
// its exact mode and uniform index register before emitting Maxwell IPA.
constexpr IsaRow ReviewedIpaUniform{"IPA.INDEXED/verified",
    {0x3fffffffU, 0x000000ffU, 0x080e40ffU, 0xfffffe00U}};
} // namespace

const IsaRow* FindOpcodeRow(u32 op12) {
    switch (op12 & 0xfff) {
    case 0x34e: return &StaticLepc;
    case 0x357: return &StaticAtExit;
    case 0x957: return &ClearAtExit;
    case 0x59f: return &VerifiedSured;
    case 0x80d: return &ReviewedCsmtest;
    case 0x322: return &ReviewedPhysicalAst;
    case 0x923: return &ReviewedIsbeRead;
    case 0x927: return &ReviewedIsbeWrite;
    case 0x243: return &ReviewedF2IP;
    case 0xb9d: return &ReviewedSustByte;
    case 0xf69: return &ReviewedTmmlUniform;
    case 0xf6c: return &ReviewedTxdUniform;
    case 0x526: return &ReviewedIpaUniform;
    default: return Opcodes.slots[op12 & 0xfff];
    }
}
int FirstUnreviewedBit(const Instruction& instruction, const IsaRow& row) {
    for (u32 i = 0; i != 4; ++i) {
        const u32 unknown = instruction.words[i] & ~row.known[i];
        if (unknown) return static_cast<int>(i * 32U + static_cast<u32>(std::countr_zero(unknown)));
    }
    return -1;
}
ProgramProbe ProbeProgram(std::span<const u8> code) {
    ProgramProbe result;
    if (code.empty()) return result;
    if (code.size() % sizeof(Instruction)) {
        result.status = ProbeStatus::InvalidSize;
        return result;
    }
    if (code.size() / sizeof(Instruction) > MaxInstructions) {
        result.status = ProbeStatus::TooManyInstructions;
        return result;
    }

    result.instructions = static_cast<u32>(code.size() / sizeof(Instruction));
    result.status = ProbeStatus::Recognized;
    for (u32 i = 0; i != result.instructions; ++i) {
        Instruction inst{};
        // Explicit little-endian decode, without alignment or host-endianness
        // assumptions and without reading beyond the supplied byte range.
        const u8* p = code.data() + i * sizeof(Instruction);
        for (u32 w = 0; w != 4; ++w) {
            for (u32 byte = 0; byte != 4; ++byte) {
                inst.words[w] |= u32{p[w * 4 + byte]} << (byte * 8);
            }
        }
        const u32 op12 = inst.words[0] & 0xfff;
        const IsaRow* row = FindOpcodeRow(op12);
        if (!row) {
            if (result.status == ProbeStatus::Recognized ||
                result.status == ProbeStatus::UnreviewedFields) {
                result.status = ProbeStatus::UnknownOpcode;
                result.first_problem_index = i;
                result.first_problem_opcode = op12;
            }
            continue;
        }
        ++result.recognized;
        const auto kind = Classify(op12).kind;
        if (kind != OpKind::Plain && kind != OpKind::Nop) ++result.control_flow;
        const int unknown_bit = FirstUnreviewedBit(inst, *row);
        if (unknown_bit >= 0) {
            ++result.unreviewed_fields;
            if (result.status == ProbeStatus::Recognized) {
                result.status = ProbeStatus::UnreviewedFields;
                result.first_problem_index = i;
                result.first_problem_opcode = op12;
                result.first_unknown_bit = unknown_bit;
            }
        }
    }
    return result;
}
} // namespace Shader::Ampere
