// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Research-only Ampere -> Maxwell lowering handoff. It returns a bounded
// legacy instruction stream, NOT a compiled shader nor an executable pipeline.
#include <optional>
#include <span>
#include <string_view>
#include <vector>
#include "common/common_types.h"
#include "shader_recompiler/frontend/ampere/probe.h"
#include "shader_recompiler/frontend/ampere/native_indirect_branch_plan.h"
#include "shader_recompiler/frontend/ampere/native_stage_buffer.h"

namespace Shader::Ampere {
enum class LowerBridgeStatus : u8 {
    Ready,
    InvalidInput,
    UnrecognizedOpcode,
    UnreviewedFields,
    UnsupportedSemantics,
    InvalidOutput,
};
struct LowerBridgeResult {
    LowerBridgeStatus status{LowerBridgeStatus::InvalidInput};
    ProgramProbe preflight{};
    std::vector<u64> maxwell_instructions{};
    std::vector<u32> source_instruction_offsets{};
    u32 consumed_native_bytes{};
    u32 failed_native_byte_offset{};
    // The Ampere TEX/TLD descriptor bank chosen by the native lowering.
    // Never infer it from the original Maxwell bindless register.
    u32 required_texture_buffer{~0U};
    std::string_view reason{};
    [[nodiscard]] bool Ready() const { return status == LowerBridgeStatus::Ready; }
};
// A real, tested translation for precisely the native instructions supported
// by the pinned upstream lowering table. Fail-closed for every other opcode,
// unreviewed bit, branch relocation or unsupported semantic. No guest I/O.
[[nodiscard]] LowerBridgeResult LowerReviewedToMaxwell(
    std::span<const u8> native_code,
    std::span<const NativeIndirectBranchPlan> indirect_dispatch = {},
    std::optional<u64> native_code_address = std::nullopt,
    NativeStageBufferProgram stage_buffer_program = NativeStageBufferProgram::Legacy);
} // namespace Shader::Ampere
