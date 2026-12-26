// SPDX-License-Identifier: GPL-3.0-or-later
#include "video_core/ns2_shader_spirv_compile.h"
#include <exception>
#include <memory>
#include <utility>
#include "core/hle/service/nvdrv/devices/native_gpu_process_registry.h"
#include "video_core/native_shader_capture.h"
#include "shader_recompiler/frontend/ampere/maxwell_environment.h"
#include "shader_recompiler/frontend/ampere/native_qmd_compute_environment.h"
#include "shader_recompiler/frontend/ampere/renderer_spirv_bridge.h"
#include "shader_recompiler/frontend/ampere/native_graphics_stage_policy.h"

namespace VideoCommon {
Shader::Ampere::NativeSpirvResult CompileCapturedNs2ComputeSpirvFromReader(
    const Kernel::KProcess* process,
    std::unique_ptr<Shader::Environment> original,
    u64 gpu_program_address,
    Shader::Ampere::GuestShaderRead read,
    void* context,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Ampere::NativeTranslationCache* cache,
    Shader::Backend::Bindings initial_bindings) {
    using Shader::Ampere::NativeSpirvStatus;
    auto& registry = Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
    const auto session = registry.CaptureTicket(process);
    if (!session) return {NativeSpirvStatus::InactiveSession, {}};
    if (!read || !original ||
        original->ShaderStage() != Shader::Stage::Compute)
        return {NativeSpirvStatus::UnsupportedStage, {}};
    try {
        auto captured = Shader::Ampere::CaptureNativeComputeShader(
            gpu_program_address, read, context, cache);
        if (!registry.IsCurrent(*session))
            return {NativeSpirvStatus::InactiveSession, {}};
        if (!captured.Ready())
            return {NativeSpirvStatus::InvalidImage, {}};
        auto env = Shader::Ampere::NativeMaxwellEnvironment::CreateComputeOwned(
            std::move(original), std::move(captured.image));
        if (!env)
            return {NativeSpirvStatus::InvalidImage, {}};
        auto compiled = Shader::Ampere::CompileReviewedNativeComputeSpirv(
            *env, host_info, profile, runtime_info, initial_bindings);
        if (!registry.IsCurrent(*session))
            return {NativeSpirvStatus::InactiveSession, {}};
        return compiled;
    } catch (const std::exception&) {
        return {NativeSpirvStatus::CompilationFailed, {}};
    }
}

Shader::Ampere::NativeSpirvResult CompileCapturedNs2ComputeSpirv(
    Tegra::MemoryManager& memory,
    const Kernel::KProcess* process,
    std::unique_ptr<Shader::Environment> original,
    u64 gpu_program_address,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Ampere::NativeTranslationCache* cache,
    Shader::Backend::Bindings initial_bindings) {
    return CompileCapturedNs2ComputeSpirvFromReader(
        process, std::move(original), gpu_program_address,
        ReadNs2GpuShader, &memory, host_info, profile, runtime_info,
        cache, initial_bindings);
}

Shader::Ampere::NativeSpirvResult CompileCapturedNs2QmdComputeSpirv(
    Tegra::MemoryManager& memory,
    const Kernel::KProcess* process,
    const Tegra::NativeComputeLaunch& launch,
    std::unique_ptr<Shader::Environment> texture_metadata,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Ampere::NativeTranslationCache* cache,
    Shader::Backend::Bindings initial_bindings) {
    return CompileCapturedNs2QmdComputeSpirvWithResources(
        memory, process, launch, std::move(texture_metadata),
        host_info, profile, runtime_info, nullptr, cache, initial_bindings);
}

Shader::Ampere::NativeSpirvResult CompileCapturedNs2QmdComputeSpirvWithResources(
    Tegra::MemoryManager& memory,
    const Kernel::KProcess* process,
    const Tegra::NativeComputeLaunch& launch,
    std::unique_ptr<Shader::Environment> texture_metadata,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Ampere::NativeQmdResourcePlan* resources,
    Shader::Ampere::NativeTranslationCache* cache,
    Shader::Backend::Bindings initial_bindings) {
    using Shader::Ampere::NativeSpirvStatus;
    // A rejected or stale compilation may never leave the caller's old
    // resource plan behind for accidental use with a new shader/session.
    if (resources) *resources = {};
    // All shader bytes AND descriptor words come from this specific guest
    // process. Reject a stale process generation before and after both phases.
    auto& registry = Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
    const auto session = registry.CaptureTicket(process);
    if (!session) return {NativeSpirvStatus::InactiveSession, {}};
    try {
        auto native = std::make_unique<Shader::Ampere::NativeQmdComputeEnvironment>(
            launch, ReadNs2GpuShader, &memory, std::move(texture_metadata));
        auto* const resource_owner = native.get();
        Shader::Ampere::NativeQmdComputeCbufCapture cbuf_capture{
            &launch, ReadNs2GpuShader, &memory};
        auto captured = Shader::Ampere::CaptureNativeComputeShaderChecked(
            launch.program_address, ReadNs2GpuShader, &memory,
            Shader::Ampere::ReadNativeQmdComputeCaptureCbuf, &cbuf_capture,
            cache);
        if (!registry.IsCurrent(*session))
            return {NativeSpirvStatus::InactiveSession, {}};
        if (!captured.Ready())
            return {NativeSpirvStatus::InvalidImage, {}};
        auto env = Shader::Ampere::NativeMaxwellEnvironment::CreateComputeOwned(
            std::move(native), std::move(captured.image));
        if (!env) return {NativeSpirvStatus::InvalidImage, {}};
        u32 enabled_cbuf_mask{};
        for (u32 bank = 0; bank < launch.constant_buffers.size(); ++bank) {
            if (launch.constant_buffers[bank].enabled)
                enabled_cbuf_mask |= u32{1} << bank;
        }
        auto compiled = Shader::Ampere::CompileReviewedNativeComputeSpirv(
            *env, host_info, profile, runtime_info, initial_bindings,
            enabled_cbuf_mask);
        if (!registry.IsCurrent(*session))
            return {NativeSpirvStatus::InactiveSession, {}};
        if (!compiled.ComputeMetadataReady()) return compiled;
        // resource_owner is owned by 'env' through NativeMaxwellEnvironment.
        // It remains alive until this call returns and must not escape.
        auto plan = resource_owner->BuildResourcePlan(*compiled.info);
        if (!registry.IsCurrent(*session))
            return {NativeSpirvStatus::InactiveSession, {}};
        if (!plan) return {NativeSpirvStatus::InvalidImage, {}};
        plan->null_storage_allowed = compiled.native_guarded_only_storage;
        // Even a correctly reflected writable SSBO is not proof that
        // every atomic byte lies within its live QMD3 descriptor length.
        // The shared SPIR-V emitter has no general dynamic bounds check.
        // Validate the maximum byte extent of both static offsets and
        // strictly aligned AND-masked or literal-sized unsigned bitfield
        // extracted offsets, optionally with a checked constant shift
        // and aligned base, BEFORE publishing the resource plan.
        // The atomic's actual guest GMMU base must also be aligned and
        // within the native 49-bit range; no guessed Vulkan binding.
        if (!Shader::Ampere::NativeQmdAtomicSpansFitBindings(
                std::span<const Shader::Ampere::NativeAtomicSpan>{
                    compiled.native_atomic_spans.data(), compiled.native_atomic_spans.size()},
                plan->storage_buffers, plan->null_storage_allowed))
            return {NativeSpirvStatus::InvalidImage, {}};
        // The caller receives owned metadata, NOT a borrowed guest pointer.
        // Shader dispatch is still forbidden until Vulkan binds/validates
        // target resources and orders the native compute fence.
        if (resources) *resources = std::move(*plan);
        return compiled;
    } catch (const std::exception&) {
        return {NativeSpirvStatus::CompilationFailed, {}};
    }
}

Shader::Ampere::NativeSpirvResult CompileCapturedNs2GraphicsSpirvFromReader(
    const Kernel::KProcess* process,
    std::unique_ptr<Shader::Environment> original,
    u64 gpu_program_address,
    Shader::Ampere::GuestShaderRead read,
    void* context,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Ampere::NativeTranslationCache* cache,
    bool exits_to_dispatcher,
    Shader::Backend::Bindings initial_bindings) {
    using Shader::Ampere::NativeSpirvStatus;
    auto& registry = Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
    const auto session = registry.CaptureTicket(process);
    if (!session) return {NativeSpirvStatus::InactiveSession, {}};
    // Neither the old VertexB entry nor the new stage-aware entry can
    // autodetect games or borrow any Switch 1 shader bytes/cache keys.
    if (!read || !original)
        return {NativeSpirvStatus::InvalidImage, {}};
    if (!Shader::Ampere::IsStandaloneNativeGraphicsStage(original->ShaderStage()))
        return {NativeSpirvStatus::UnsupportedStage, {}};
    try {
        auto captured = Shader::Ampere::CaptureNativeGraphicsShader(
            gpu_program_address, static_cast<u32>(original->ShaderStage()),
            read, context, cache);
        if (!registry.IsCurrent(*session))
            return {NativeSpirvStatus::InactiveSession, {}};
        if (!captured.Ready())
            return {NativeSpirvStatus::InvalidImage, {}};
        auto env = Shader::Ampere::NativeMaxwellEnvironment::CreateOwned(
            std::move(original), std::move(captured.image));
        if (!env)
            return {NativeSpirvStatus::InvalidImage, {}};
        // Only a complete, independently owned module escapes this call.
        // Existing Vulkan pipeline/layout construction is NOT overridden.
        auto compiled = Shader::Ampere::CompileReviewedNativeGraphicsSpirv(
            *env, host_info, profile, runtime_info, exits_to_dispatcher,
            initial_bindings);
        // A teardown/reopen or owner re-registration during compilation must
        // never publish a module, even when the process address was reused.
        if (!registry.IsCurrent(*session))
            return {NativeSpirvStatus::InactiveSession, {}};
        return compiled;
    } catch (const std::exception&) {
        return {NativeSpirvStatus::CompilationFailed, {}};
    }
}

Shader::Ampere::NativeSpirvResult CompileCapturedNs2MergedVertexSpirvFromReader(
    const Kernel::KProcess* process,
    std::unique_ptr<Shader::Environment> original_a,
    std::unique_ptr<Shader::Environment> original_b,
    u64 gpu_address_a,
    u64 gpu_address_b,
    Shader::Ampere::GuestShaderRead read,
    void* context,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Ampere::NativeTranslationCache* cache,
    Shader::Backend::Bindings initial_bindings) {
    using Shader::Ampere::NativeSpirvStatus;
    auto& registry=Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
    const auto session=registry.CaptureTicket(process);
    if (!session) return {NativeSpirvStatus::InactiveSession, {}};
    if (!read || !original_a || !original_b)
        return {NativeSpirvStatus::InvalidImage, {}};
    if (original_a->ShaderStage()!=Shader::Stage::VertexA ||
        original_b->ShaderStage()!=Shader::Stage::VertexB ||
        gpu_address_a==gpu_address_b)
        return {NativeSpirvStatus::UnsupportedStage, {}};
    try {
        const auto captured_a=Shader::Ampere::CaptureNativeGraphicsShader(
            gpu_address_a,static_cast<u32>(Shader::Stage::VertexA),
            read,context,cache);
        if (!registry.IsCurrent(*session))
            return {NativeSpirvStatus::InactiveSession, {}};
        if (!captured_a.Ready())
            return {NativeSpirvStatus::InvalidImage, {}};
        const auto captured_b=Shader::Ampere::CaptureNativeGraphicsShader(
            gpu_address_b,static_cast<u32>(Shader::Stage::VertexB),
            read,context,cache);
        if (!registry.IsCurrent(*session))
            return {NativeSpirvStatus::InactiveSession, {}};
        if (!captured_b.Ready())
            return {NativeSpirvStatus::InvalidImage, {}};
        auto env_a=Shader::Ampere::NativeMaxwellEnvironment::CreateOwned(
            std::move(original_a),captured_a.image);
        auto env_b=Shader::Ampere::NativeMaxwellEnvironment::CreateOwned(
            std::move(original_b),captured_b.image);
        if (!env_a || !env_b)
            return {NativeSpirvStatus::InvalidImage, {}};
        auto result=Shader::Ampere::CompileReviewedNativeMergedVertexSpirv(
            *env_a,*env_b,host_info,profile,runtime_info,initial_bindings);
        if (!registry.IsCurrent(*session))
            return {NativeSpirvStatus::InactiveSession, {}};
        return result;
    } catch (const std::exception&) {
        return {NativeSpirvStatus::CompilationFailed, {}};
    }
}

Shader::Ampere::NativeSpirvResult CompileCapturedNs2MergedVertexSpirv(
    Tegra::MemoryManager& memory,
    const Kernel::KProcess* process,
    std::unique_ptr<Shader::Environment> original_a,
    std::unique_ptr<Shader::Environment> original_b,
    u64 gpu_address_a,
    u64 gpu_address_b,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Ampere::NativeTranslationCache* cache,
    Shader::Backend::Bindings initial_bindings) {
    return CompileCapturedNs2MergedVertexSpirvFromReader(
        process,std::move(original_a),std::move(original_b),
        gpu_address_a,gpu_address_b,ReadNs2GpuShader,&memory,
        host_info,profile,runtime_info,cache,initial_bindings);
}

Shader::Ampere::NativeSpirvResult CompileCapturedNs2VertexSpirvFromReader(
    const Kernel::KProcess* process,
    std::unique_ptr<Shader::Environment> original,
    u64 gpu_program_address,
    Shader::Ampere::GuestShaderRead read,
    void* context,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Ampere::NativeTranslationCache* cache,
    bool exits_to_dispatcher) {
    if (original && original->ShaderStage() != Shader::Stage::VertexB)
        return {Shader::Ampere::NativeSpirvStatus::UnsupportedStage, {}};
    return CompileCapturedNs2GraphicsSpirvFromReader(
        process, std::move(original), gpu_program_address, read, context,
        host_info, profile, runtime_info, cache, exits_to_dispatcher);
}

Shader::Ampere::NativeSpirvResult CompileCapturedNs2GraphicsSpirv(
    Tegra::MemoryManager& memory,
    const Kernel::KProcess* process,
    std::unique_ptr<Shader::Environment> original,
    u64 gpu_program_address,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Ampere::NativeTranslationCache* cache,
    bool exits_to_dispatcher,
    Shader::Backend::Bindings initial_bindings) {
    return CompileCapturedNs2GraphicsSpirvFromReader(
        process, std::move(original), gpu_program_address,
        ReadNs2GpuShader, &memory, host_info, profile, runtime_info,
        cache, exits_to_dispatcher, initial_bindings);
}

Shader::Ampere::NativeSpirvResult CompileCapturedNs2VertexSpirv(
    Tegra::MemoryManager& memory,
    const Kernel::KProcess* process,
    std::unique_ptr<Shader::Environment> original,
    u64 gpu_program_address,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Ampere::NativeTranslationCache* cache,
    bool exits_to_dispatcher) {
    return CompileCapturedNs2VertexSpirvFromReader(
        process, std::move(original), gpu_program_address,
        ReadNs2GpuShader, &memory, host_info, profile, runtime_info,
        cache, exits_to_dispatcher);
}
} // namespace VideoCommon
