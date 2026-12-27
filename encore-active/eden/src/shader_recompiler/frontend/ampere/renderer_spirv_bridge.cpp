// SPDX-License-Identifier: GPL-3.0-or-later
#include "shader_recompiler/frontend/ampere/renderer_spirv_bridge.h"
#include <array>
#include <cstddef>
#include <exception>
#include <utility>
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/frontend/ampere/ir_bridge.h"
#include "shader_recompiler/frontend/ampere/native_indirect_cbuf.h"
#include "shader_recompiler/frontend/ampere/native_global_atomic_binding.h"
#include "shader_recompiler/frontend/ampere/native_graphics_stage_policy.h"
#include "shader_recompiler/frontend/maxwell/translate_program.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "shader_recompiler/profile.h"
#include "shader_recompiler/runtime_info.h"

namespace Shader::Ampere {
NativeSpirvResult CompileReviewedNativeGraphicsSpirv(
    NativeMaxwellEnvironment& env,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    bool exits_to_dispatcher,
    Shader::Backend::Bindings initial_bindings) {
    // Standalone Fragment is safe only with the real caller's stage-specific
    // RuntimeInfo. Do not pretend VertexA is merged or synthesize tessellation
    // interfaces, geometry linkage or compute QMD metadata.
    if (!IsStandaloneNativeGraphicsStage(env.ShaderStage()))
        return {NativeSpirvStatus::UnsupportedStage, {}};
    if (!env.Image().ValidForCompiler() ||
        env.Image().native_stage != static_cast<u32>(env.ShaderStage()))
        return {NativeSpirvStatus::InvalidImage, {}};
    try {
        Shader::ObjectPool<Shader::IR::Inst> inst_pool{8192};
        Shader::ObjectPool<Shader::IR::Block> block_pool{512};
        Shader::ObjectPool<Shader::Maxwell::Flow::Block> flow_pool{512};
        auto ir = TranslateReviewedGraphicsIR(
            inst_pool, block_pool, flow_pool, env, host_info, exits_to_dispatcher);
        if (ir.stage != env.ShaderStage() || ir.blocks.empty())
            return {NativeSpirvStatus::CompilationFailed, {}};
        // The production renderer builds its own RuntimeInfo from the
        // pipeline key and bound device features; never invent these here.
        Shader::Maxwell::ConvertLegacyToGeneric(ir, runtime_info);
        Shader::Backend::Bindings bindings{initial_bindings};
        NativeSpirvCbufBoundsScope native_bounds;
        Shader::Optimization::LimitSampledTextureArrays(ir, host_info);
        auto words = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime_info, ir,
                                                        bindings);
        std::string header_diagnostic;
        if (!ValidateNativeSpirvModuleHeader(words, &header_diagnostic)) {
            NativeSpirvResult result;
            result.status = NativeSpirvStatus::InvalidModule;
            result.diagnostic = std::move(header_diagnostic);
            return result;
        }
        return {NativeSpirvStatus::Ready, std::move(words),
                std::move(ir.info), bindings, env.ShaderStage()};
    } catch (const std::exception&) {
        // No partial shader publication or fallback to raw NS2 GMMU bytes.
        return {NativeSpirvStatus::CompilationFailed, {}};
    }
}
NativeSpirvResult CompileReviewedNativeMergedVertexSpirv(
    NativeMaxwellEnvironment& vertex_a,
    NativeMaxwellEnvironment& vertex_b,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Backend::Bindings initial_bindings) {
    if (vertex_a.ShaderStage()!=Shader::Stage::VertexA ||
        vertex_b.ShaderStage()!=Shader::Stage::VertexB ||
        !vertex_a.Image().ValidForCompiler() || !vertex_b.Image().ValidForCompiler() ||
        vertex_a.Image().native_stage!=static_cast<u32>(Shader::Stage::VertexA) ||
        vertex_b.Image().native_stage!=static_cast<u32>(Shader::Stage::VertexB))
        return {NativeSpirvStatus::UnsupportedStage, {}};
    try {
        // Preserve the exact upstream order: translate both independently,
        // merge with the actual Maxwell VertexA/B IR passes, then lower to
        // SPIR-V only once for the combined VertexB stage.
        Shader::ObjectPool<Shader::IR::Inst> inst_pool{16384};
        Shader::ObjectPool<Shader::IR::Block> block_pool{1024};
        Shader::ObjectPool<Shader::Maxwell::Flow::Block> flow_pool{1024};
        auto ir_a=TranslateReviewedGraphicsIR(
            inst_pool,block_pool,flow_pool,vertex_a,host_info,true);
        auto ir_b=TranslateReviewedGraphicsIR(
            inst_pool,block_pool,flow_pool,vertex_b,host_info,false);
        if (ir_a.stage!=Shader::Stage::VertexA ||
            ir_b.stage!=Shader::Stage::VertexB ||
            ir_a.blocks.empty() || ir_b.blocks.empty())
            return {NativeSpirvStatus::CompilationFailed, {}};
        auto merged=Shader::Maxwell::MergeDualVertexPrograms(ir_a,ir_b,vertex_b);
        if (merged.stage!=Shader::Stage::VertexB || merged.blocks.empty())
            return {NativeSpirvStatus::CompilationFailed, {}};
        Shader::Maxwell::ConvertLegacyToGeneric(merged,runtime_info);
        Shader::Backend::Bindings bindings{initial_bindings};
        NativeSpirvCbufBoundsScope native_bounds;
        Shader::Optimization::LimitSampledTextureArrays(merged, host_info);
        auto words=Shader::Backend::SPIRV::EmitSPIRV(
            profile,runtime_info,merged,bindings);
        std::string header_diagnostic;
        if (!ValidateNativeSpirvModuleHeader(words, &header_diagnostic)) {
            NativeSpirvResult result;
            result.status = NativeSpirvStatus::InvalidModule;
            result.diagnostic = std::move(header_diagnostic);
            return result;
        }
        return {NativeSpirvStatus::Ready,std::move(words),
                std::move(merged.info),bindings, Shader::Stage::VertexB};
    } catch (const std::exception&) {
        return {NativeSpirvStatus::CompilationFailed, {}};
    }
}

NativeSpirvResult CompileReviewedNativeComputeSpirv(
    NativeMaxwellEnvironment& env,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Backend::Bindings initial_bindings,
    u32 qmd_enabled_cbuf_mask) {
    const auto failed = [](NativeSpirvStatus status, std::string reason) {
        NativeSpirvResult result;
        result.status = status;
        result.diagnostic = std::move(reason);
        return result;
    };
    if (env.ShaderStage() != Shader::Stage::Compute ||
        !env.Image().ValidForCompiler() ||
        env.Image().native_stage != static_cast<u32>(Shader::Stage::Compute))
        return failed(NativeSpirvStatus::UnsupportedStage,
                      "compute environment stage/image mismatch");
    try {
        Shader::ObjectPool<Shader::IR::Inst> inst_pool{8192};
        Shader::ObjectPool<Shader::IR::Block> block_pool{512};
        Shader::ObjectPool<Shader::Maxwell::Flow::Block> flow_pool{512};
        auto ir = TranslateReviewedComputeIR(
            inst_pool, block_pool, flow_pool, env, host_info);
        if (ir.stage != Shader::Stage::Compute || ir.blocks.empty())
            return failed(NativeSpirvStatus::CompilationFailed, "empty or non-compute IR");
        // The common translator's NVN helper skips write-only global
        // shaders. Reconstruct ONLY provable Compute CBUF0 descriptors
        // before the shared SPIR-V global load/store helper is emitted.
        // Preserve sparse NVN slot identities; absent CBUF0 and ambiguous
        // descriptors remain rejected. The NS1 translator is untouched.
        if (!NormalizeNativeQmdGlobalStoreOnlyInfo(ir.info, qmd_enabled_cbuf_mask))
            return failed(NativeSpirvStatus::CompilationFailed,
                          "NormalizeNativeQmdGlobalStoreOnlyInfo");
        Shader::Maxwell::ConvertLegacyToGeneric(ir, runtime_info);
        // QMD3 has eight physical Compute CBUF slots; do not emit the
        // generic fourteen-slot OpSwitch or bind phantom descriptors.
        if (!NormalizeNativeQmdIndirectCbufIR(ir, qmd_enabled_cbuf_mask))
            return failed(NativeSpirvStatus::CompilationFailed,
                          "NormalizeNativeQmdIndirectCbufIR");
        // Complete the shared upstream GlobalMemoryToStorageBufferPass for
        // canonical QMD3 pointer-derived atomics (CBUF0 slot address plus
        // constant byte offset). All non-provable guest pointers fail closed.
        if (!NativeAtomic::Rewrite(ir))
            return failed(NativeSpirvStatus::CompilationFailed, "NativeAtomic::Rewrite");
        // An unresolved global atomic has no SPIR-V emitter. The shared
        // storage backend also implements some 64-bit atomics as
        // non-atomic stores when the Vulkan feature is missing. Never
        // publish such a QMD3 shader as an executing GPU atomic.
        if (!NativeQmdAtomicStorageIRAdmissible(ir, profile))
            return failed(NativeSpirvStatus::CompilationFailed,
                          "NativeQmdAtomicStorageIRAdmissible");
        // Collect constant or statically proven atomic spans, and admit
        // remaining U32 dynamic byte offsets as runtime-bounded. The SPIR-V
        // storage atomic emitter checks every dynamic offset against the
        // live CBUF descriptor size word before the atomic access.
        const auto atomic_spans = CollectNativeQmdAtomicSpans(ir, true);
        if (!atomic_spans)
            return failed(NativeSpirvStatus::CompilationFailed,
                          "CollectNativeQmdAtomicSpans");
        // Per-slot proof for clean null SSBO descriptors: every IR access
        // to the slot must be either a plain storage load/store or a storage
        // atomic with a non-immediate U32 offset. Native Compute SPIR-V
        // guards both against the live CBUF length word (plain loads return
        // zero and plain stores are skipped when the element does not fit).
        // An immediate-offset atomic skips that emitted guard and marks the
        // slot unguarded; its span is checked statically at dispatch.
        u64 guarded_only_storage{};
        bool has_plain_storage{};
        bool plain_storage_cbuf_ok = true;
        {
            std::array<bool, 64> accessed{};
            std::array<bool, 64> unguarded{};
            for (const Shader::IR::Block* const block : ir.blocks) {
                if (!block) {
                    accessed.fill(true);
                    unguarded.fill(true);
                    plain_storage_cbuf_ok = false;
                    break;
                }
                for (const Shader::IR::Inst& inst : block->Instructions()) {
                    const auto op = inst.GetOpcode();
                    bool storage_access = false;
                    bool guarded = false;
                    bool plain = false;
                    if (op >= Shader::IR::Opcode::LoadStorageU8 &&
                        op <= Shader::IR::Opcode::WriteStorage128) {
                        storage_access = true;
                        guarded = true;
                        plain = true;
                    } else if (op >= Shader::IR::Opcode::StorageAtomicIAdd32 &&
                               op <= Shader::IR::Opcode::StorageAtomicMaxF32x2) {
                        storage_access = true;
                        const auto offset = inst.Arg(1);
                        guarded = !offset.IsImmediate() &&
                                  offset.Type() == Shader::IR::Type::U32;
                    }
                    if (!storage_access) continue;
                    const auto binding = inst.Arg(0);
                    if (!binding.IsImmediate() ||
                        binding.Type() != Shader::IR::Type::U32) {
                        accessed.fill(true);
                        unguarded.fill(true);
                        if (plain)
                            plain_storage_cbuf_ok = false;
                        break;
                    }
                    if (binding.U32() >= accessed.size()) {
                        if (plain)
                            plain_storage_cbuf_ok = false;
                        continue;
                    }
                    accessed[binding.U32()] = true;
                    if (!guarded) unguarded[binding.U32()] = true;
                    if (!plain) continue;
                    has_plain_storage = true;
                    // The emitter reads the live 16-byte QMD CBUF descriptor
                    // length word for this slot. Require a declared, enabled
                    // bank and reflected record word, as for guarded atomics.
                    if (binding.U32() >= ir.info.storage_buffers_descriptors.size()) {
                        plain_storage_cbuf_ok = false;
                        continue;
                    }
                    const auto& storage =
                        ir.info.storage_buffers_descriptors[binding.U32()];
                    bool bank_declared = false;
                    for (const auto& cbuf : ir.info.constant_buffer_descriptors) {
                        if (storage.cbuf_index >= cbuf.index &&
                            storage.cbuf_index - cbuf.index < cbuf.count)
                            bank_declared = true;
                    }
                    if (storage.count != 1 ||
                        storage.cbuf_index >=
                            Shader::Ampere::kNativeQmdIndirectCbufBanks ||
                        !(ir.info.constant_buffer_mask &
                          (u32{1} << storage.cbuf_index)) ||
                        (storage.cbuf_offset & 7U) ||
                        storage.cbuf_offset > 0x10000U - 16U ||
                        ir.info.constant_buffer_used_sizes[storage.cbuf_index] <
                            storage.cbuf_offset + 16U ||
                        !bank_declared)
                        plain_storage_cbuf_ok = false;
                }
                if (!plain_storage_cbuf_ok)
                    break;
            }
            if (!plain_storage_cbuf_ok)
                return failed(NativeSpirvStatus::CompilationFailed,
                              "plain storage CBUF bounds unavailable");
            for (std::size_t i = 0; i < accessed.size(); ++i) {
                if (accessed[i] && !unguarded[i])
                    guarded_only_storage |= u64{1} << i;
            }
        }
        // The shared SPIR-V global load/store accessor directly reads
        // cbufs[bank].U32x2 (address) and .U32 (length). Those uniform
        // types must exist even when the Ampere guest's direct LDC usage
        // never referenced them. Do this ONLY for the native Compute IR;
        // the Switch 1 translator and renderer remain untouched.
        if (ir.info.uses_global_memory) {
            if (!profile.support_int64 || !profile.support_descriptor_aliasing ||
                ir.info.storage_buffers_descriptors.empty())
                return failed(NativeSpirvStatus::CompilationFailed,
                              "global memory feature or descriptor count");
            if (!Shader::HasCompleteNativeQmdStorageRoutes(ir.info))
                return failed(NativeSpirvStatus::CompilationFailed,
                              "incomplete storage routes");
            for (u32 i = 0; i < ir.info.storage_buffers_descriptors.size(); ++i) {
                const auto& storage = ir.info.storage_buffers_descriptors[i];
                if (storage.count != 1)
                    return failed(NativeSpirvStatus::CompilationFailed,
                                  "global storage descriptor count != 1");
                if (!Shader::IsNvnStorageBufferUsed(ir.info, storage) &&
                    !Shader::IsDirectNativeQmdStorageBinding(ir.info, i))
                    return failed(NativeSpirvStatus::CompilationFailed,
                                  "global storage route missing");
                // Global address is emitted as a U32x2 at offset / 8;
                // the QMD descriptor reader instead uses the literal byte
                // offset. Reject +4 aliases before producing SPIR-V.
                if (storage.cbuf_offset & 7U)
                    return failed(NativeSpirvStatus::CompilationFailed,
                                  "global storage cbuf offset alias");
                if (storage.cbuf_offset > 0x10000U - 16U ||
                    ir.info.constant_buffer_used_sizes[storage.cbuf_index] <
                        storage.cbuf_offset + 16U)
                    return failed(NativeSpirvStatus::CompilationFailed,
                                  "global storage cbuf range");
                bool bank_declared = false;
                for (const auto& cbuf : ir.info.constant_buffer_descriptors) {
                    if (storage.cbuf_index >= cbuf.index &&
                        storage.cbuf_index - cbuf.index < cbuf.count)
                        bank_declared = true;
                }
                if (!bank_declared)
                    return failed(NativeSpirvStatus::CompilationFailed,
                                  "global storage CBUF bank undeclared");
            }
            ir.info.used_constant_buffer_types |=
                Shader::IR::Type::U32 | Shader::IR::Type::U32x2;
        }
        // Runtime-bounded storage atomics and guarded plain storage
        // accesses read the CBUF size word through cbufs[bank].U32 even when
        // the guest never loaded a U32 directly.
        if (!atomic_spans->empty() || has_plain_storage)
            ir.info.used_constant_buffer_types |= Shader::IR::Type::U32;
        Shader::Backend::Bindings bindings{initial_bindings};
        NativeSpirvCbufBoundsScope native_bounds;
        Shader::Optimization::LimitSampledTextureArrays(ir, host_info);
        auto words = Shader::Backend::SPIRV::EmitSPIRV(profile, runtime_info, ir, bindings);
        std::string header_diagnostic;
        if (!ValidateNativeSpirvModuleHeader(words, &header_diagnostic))
            return failed(NativeSpirvStatus::InvalidModule,
                          std::move(header_diagnostic));
        NativeSpirvResult result{NativeSpirvStatus::Ready, std::move(words),
                                 std::move(ir.info), bindings, Shader::Stage::Compute,
                                 std::move(*atomic_spans)};
        result.native_guarded_only_storage = guarded_only_storage;
        return result;
    } catch (const std::exception& e) {
        return failed(NativeSpirvStatus::CompilationFailed,
                      std::string("exception: ") + e.what());
    }
}

NativeSpirvResult CompileReviewedNativeVertexSpirv(
    NativeMaxwellEnvironment& env,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    bool exits_to_dispatcher) {
    if (env.ShaderStage() != Shader::Stage::VertexB)
        return {NativeSpirvStatus::UnsupportedStage, {}};
    return CompileReviewedNativeGraphicsSpirv(
        env, host_info, profile, runtime_info, exits_to_dispatcher);
}
} // namespace Shader::Ampere
