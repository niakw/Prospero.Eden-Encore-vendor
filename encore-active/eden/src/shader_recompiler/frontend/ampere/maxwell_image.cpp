// SPDX-License-Identifier: GPL-3.0-or-later
#include "shader_recompiler/frontend/ampere/maxwell_image.h"
#include <limits>
#include "shader_recompiler/frontend/ampere/program_address_map.h"
#include "shader_recompiler/stage.h"

namespace Shader::Ampere {
namespace {
constexpr u32 MaxwellHeaderSize = 0x50;
constexpr u32 MaxwellSchedulingPeriod = 0x20;
// Native sampled-texture CBUF ownership changes emitted descriptor bindings.
// This key is consumed by GraphicsPipelineCache: do not alias old M1 pipelines.
constexpr u64 ImageSalt = 0x4e53325053354d32ULL; // NS2PS5M2 (versioned)
constexpr u64 FnvPrime = 0x100000001b3ULL;

[[nodiscard]] u64 ImageKey(std::span<const u8> header,
                           std::span<const u8> native, u32 stage,
                           std::span<const NativeIndirectBranchPlan> indirect_dispatch,
                           std::optional<u64> native_code_address) {
    // The key is deliberately distinct from Switch 1 shader cache keys.
    // Native graphics uses this identity for its in-memory pipeline key;
    // version the salt when the lowering or descriptor semantics change.
    u64 h = 0xcbf29ce484222325ULL ^ ImageSalt;
    const auto mix = [&h](u8 b) { h = (h ^ b) * FnvPrime; };
    for (u32 shift = 0; shift < 64; shift += 8)
        mix(static_cast<u8>(ImageSalt >> shift));
    for (u32 shift = 0; shift < 32; shift += 8)
        mix(static_cast<u8>(stage >> shift));
    for (u32 shift = 0; shift < 32; shift += 8)
        mix(static_cast<u8>(native.size() >> shift));
    for (u8 byte : header) mix(byte);
    for (u8 byte : native) mix(byte);
    // LEPC references a guest shader PC, not the relocated Maxwell PC.
    // Distinct GPU code addresses with identical native bytes CANNOT
    // share a lowered image or cache identity. Preserve existing hashes
    // for shaders without a source PC and keep this value diagnostic only.
    if (native_code_address) {
        mix(0xa5);
        for (u32 shift = 0; shift < 64; shift += 8)
            mix(static_cast<u8>(*native_code_address >> shift));
    }
    // Preserve historical identities for shaders without indirect dispatch.
    // A newly resolved CBUF table must never alias an older shader key.
    for (const auto& plan : indirect_dispatch) {
        for (u32 value : {plan.branch_instruction_index,plan.raw_pc_base,
                          static_cast<u32>(plan.targets.size())})
            for (u32 shift = 0; shift < 32; shift += 8)
                mix(static_cast<u8>(value >> shift));
        for (const auto& entry : plan.targets)
            for (const u32 value : {entry.native_value, entry.native_instruction_index})
                for (u32 shift = 0; shift < 32; shift += 8)
                    mix(static_cast<u8>(value >> shift));
    }
    return h;
}
} // namespace

bool MaxwellShaderImage::ValidForCompiler() const {
    if (!Ready() || first_instruction_address != MaxwellHeaderSize ||
        instruction_end_address <= first_instruction_address ||
        instruction_end_address % sizeof(u64) ||
        code.size() > std::numeric_limits<u32>::max() / sizeof(u64) ||
        (required_texture_buffer != ~0U && required_texture_buffer >= 18) ||
        !HasNativeAddressMap(code) || code.size() < 5) return false;
    const u64 count = code[code.size() - 2];
    if (!count || count > 65536 || count + 3 > code.size()) return false;
    const auto map_start = code.size() - static_cast<std::size_t>(count) - 2;
    if (map_start != static_cast<std::size_t>(instruction_end_address / sizeof(u64)) + 1 ||
        cached_highest_address != (code.size() - 1) * sizeof(u64) ||
        code[map_start - 1] != 0) return false;
    u64 previous = 0;
    for (std::size_t i = map_start; i < code.size() - 2; ++i) {
        const u64 address = code[i];
        if (address < first_instruction_address ||
            address >= instruction_end_address ||
            address % sizeof(u64) || address % MaxwellSchedulingPeriod == 0 ||
            address < previous) return false;
        previous = address;
    }
    return true;
}

std::optional<u64> MaxwellShaderImage::ReadMaxwellInstruction(u32 addr) const {
    if (!Ready() || addr < first_instruction_address ||
        addr >= instruction_end_address || (addr & 7) ||
        (addr % MaxwellSchedulingPeriod) == 0 ||
        addr / sizeof(u64) >= code.size())
        return {};
    return code[addr / sizeof(u64)];
}

std::optional<u32> MaxwellShaderImage::TranslateNativeAddress(u32 address) const {
    if (!Ready() || !HasNativeAddressMap(code)) return {};
    const auto target = NativeProgramAddress(code, address);
    if (!target || !ReadMaxwellInstruction(*target)) return {};
    return target;
}

MaxwellShaderImage BuildMaxwellShaderImage(
    std::span<const u8> maxwell_header, std::span<const u8> native_code,
    u32 shader_stage,
    std::span<const NativeIndirectBranchPlan> indirect_dispatch,
    std::optional<u64> native_code_address) {
    MaxwellShaderImage image;
    // The LEPC PC is a source-GMMU value for a captured graphics stage,
    // not a Maxwell relocated PC. Compute has no 0x80 graphics SPH,
    // and unrecognized stages may never supply a guessed code VA.
    // Task and Mesh are appended immediately after VertexA in the
    // maintained Shader::Stage ABI; the extra modes are only reachable
    // when an authenticated NVN mesh-control environment selected them.
    constexpr u32 task_stage = static_cast<u32>(Shader::Stage::VertexA) + 1;
    constexpr u32 mesh_stage = static_cast<u32>(Shader::Stage::VertexA) + 2;
    const NativeStageBufferProgram stage_buffer_program =
        shader_stage == task_stage ? NativeStageBufferProgram::Task :
        shader_stage == mesh_stage ? NativeStageBufferProgram::Mesh :
        NativeStageBufferProgram::Legacy;
    if (native_code_address &&
        shader_stage != static_cast<u32>(Shader::Stage::VertexA) &&
        shader_stage > static_cast<u32>(Shader::Stage::Fragment) &&
        stage_buffer_program == NativeStageBufferProgram::Legacy)
        return image;
    if (maxwell_header.size() != MaxwellHeaderSize) return image;
    image.status = MaxwellImageStatus::LoweringFailed;
    auto lowered = LowerReviewedToMaxwell(native_code, indirect_dispatch, native_code_address,
                                           stage_buffer_program);
    image.lowering_status = lowered.status;
    image.failed_native_offset = lowered.failed_native_byte_offset;
    image.lowering_reason = lowered.reason;
    if (!lowered.Ready()) return image;

    // Maxwell 3-instruction groups carry an 8-byte scheduling word before
    // the following group. Reproduce the actual shader_environment ABI.
    std::vector<u64> code(MaxwellHeaderSize / sizeof(u64), 0);
    for (u32 i = 0; i != maxwell_header.size(); ++i) {
        code[i / sizeof(u64)] |= u64{maxwell_header[i]} << ((i % 8) * 8);
    }
    for (u64 instruction : lowered.maxwell_instructions) {
        if ((code.size() * sizeof(u64)) % MaxwellSchedulingPeriod == 0)
            code.push_back(0);
        code.push_back(instruction);
    }
    const auto instruction_end = code.size() * sizeof(u64);
    // Existing environment appends one unreachable padding word then the
    // map. Never hand a schedule slot / map entry to the instruction reader.
    code.push_back(0);
    AppendNativeAddressMap(code, lowered.source_instruction_offsets);
    if (code.size() > std::numeric_limits<u32>::max() / sizeof(u64))
        return MaxwellShaderImage{MaxwellImageStatus::InvalidLayout};

    const auto maxwell_end = static_cast<u32>(instruction_end);
    for (u32 source = 0; source < lowered.source_instruction_offsets.size(); ++source) {
        const u32 index = lowered.source_instruction_offsets[source];
        const u64 absolute = 0x50ULL + u64{index} * 8ULL +
                             u64{(index + 1) / 3} * 8ULL;
        if (absolute >= maxwell_end || (absolute % 32) == 0)
            return MaxwellShaderImage{MaxwellImageStatus::InvalidLayout};
    }

    image.status = MaxwellImageStatus::Ready;
    image.consumed_native_bytes = lowered.consumed_native_bytes;
    image.instruction_end_address = maxwell_end;
    image.cached_highest_address =
        static_cast<u32>((code.size() - 1) * sizeof(u64));
    image.diagnostic_cache_key = ImageKey(maxwell_header, native_code, shader_stage,
                                          indirect_dispatch, native_code_address);
    image.native_stage = shader_stage;
    image.required_texture_buffer = lowered.required_texture_buffer;
    image.code = std::move(code);
    for (u32 source = 0; source < lowered.source_instruction_offsets.size(); ++source) {
        // Validate that every lowered source instruction has a real target.
        // This is not a computed branch; keep the barrier-target rule for
        // TranslateNativeAddress (BRX and other computed branch resolvers).
        const auto target = NativeProgramAddress(image.code, source * 16, false);
        if (!target || !image.ReadMaxwellInstruction(*target))
            return MaxwellShaderImage{MaxwellImageStatus::InvalidLayout};
    }
    if (!image.ValidForCompiler()) return MaxwellShaderImage{MaxwellImageStatus::InvalidLayout};
    return image;
}
} // namespace Shader::Ampere
