// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <exception>
#include <stdexcept>
#ifdef PS5_NATIVE
#include "video_core/renderer_vulkan/guest_shader_retry_policy.h"
#endif
// ENCORE_PS5_CACHE_DIAG_BEGIN
#include <filesystem>
// ENCORE_PS5_CACHE_DIAG_END
#include "pipeline_trace_registry.h"
#include "performance.h"
#include "dev_vulkan.h"
#include "diagnostics.h"
#include <cstddef>
#include <deque>
#include <list>
#include <variant>
#include <fstream>
#include <iostream>
#include <memory>
#include <span>
#include <stop_token>
#include <thread>
#ifdef PS5_NATIVE
#include <pthread.h>
#include <sched.h>
#include <sys/param.h>
#include <sys/cpuset.h>
#include <cstdio>
#include "performance.h"
#endif

#include <vector>
#include <bit>
#include <bitset>
#include <numeric>
#include "common/cityhash.h"
#include "common/fs/fs.h"
#include "common/fs/path_util.h"
#include "common/thread_worker.h"
#include "core/core.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "shader_recompiler/frontend/maxwell/control_flow.h"
#include "shader_recompiler/frontend/maxwell/translate_program.h"
#include "shader_recompiler/runtime_info.h"
#include "shader_recompiler/program_header.h"
#include "video_core/engines/kepler_compute.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/dirty_flags.h"
#include <atomic>
#include <mutex>
#include <set>
#include <unordered_set>
#include "video_core/renderer_vulkan/vk_state_tracker.h"
#include "video_core/memory_manager.h"
#include "video_core/renderer_vulkan/fixed_pipeline_state.h"
#include "video_core/renderer_vulkan/maxwell_to_vk.h"
#include "video_core/renderer_vulkan/pipeline_helper.h"
#include "video_core/renderer_vulkan/pipeline_statistics.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_descriptor_pool.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_shader_util.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/shader_cache.h"
#include "video_core/shader_environment.h"
#include "video_core/shader_notify.h"
#include "video_core/surface.h"
#include "video_core/vulkan_common/amd_legacy_gcn.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"
#ifdef PS5_NATIVE
#include <limits>
#include <new>
#include "core/hle/service/nvdrv/devices/native_gpu_channel_registry.h"
#include "video_core/native_shader_capture.h"
#include "shader_recompiler/frontend/ampere/maxwell_environment.h"
#include "shader_recompiler/frontend/ampere/native_indirect_cbuf.h"
#include "shader_recompiler/frontend/ampere/native_graphics_stage_policy.h"
#include "shader_recompiler/stage.h"
#endif
#ifdef PS5_NATIVE
#include "shader_recompiler/frontend/ampere/renderer_spirv_bridge.h"
#include "shader_recompiler/frontend/ampere/translation_cache.h"
#include "video_core/renderer_vulkan/native_compute_compile_cache.h"
#endif
#include "video_core/gpu_logging/gpu_logging.h"

#ifdef __ANDROID__
#include "../../android/app/src/main/jni/android_settings.h"
#endif

#ifdef PS5_NATIVE
namespace VideoCommon {
void SetShaderTranslationSnapshotForThread(
    GPUVAddr texture_base, u32 texture_limit, const u8* texture_data,
    bool via_header_index, u32 viewport_transform_state,
    const u8* const* cbuf_data, const u32* cbuf_sizes, size_t cbuf_count) noexcept;
void ClearShaderTranslationSnapshotForThread() noexcept;
}
#endif

namespace Vulkan {
#ifdef PS5_NATIVE
// The compute pipeline builder exposes this Vulkan-namespace atomic counter.
extern std::atomic<unsigned> pending_first_use_compute_builds;
extern std::atomic<unsigned> pending_first_use_graphics_builds;
#endif

namespace {
#ifdef PS5_NATIVE
// Internal signal: only the NS1 parallel preparation path may request a serial retry.
struct ParallelGraphicsRetry {};
// Detailed-only, per-cache-key CPU translation/admission cost. This NEVER
// waits for the Vulkan driver worker and does not run on cache-hit draws.
// The timer ends before emitting its diagnostic, avoiding log-I/O inflation.
struct ColdShaderMissTrace {
    const char* kind;
    u64 key_hash;
    bool retry;
    bool enabled;
    ::Eden::Performance::ShaderMissStageCosts stages{};
    ::Eden::Performance::ShaderMissStageCosts* previous{};
    std::chrono::steady_clock::time_point started{};

    ColdShaderMissTrace(const char* kind_, u64 key_hash_, bool retry_)
        : kind(kind_), key_hash(key_hash_), retry(retry_),
          enabled(::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)),
          previous(enabled ? ::Eden::Performance::shader_miss_stage_active : nullptr),
          started(enabled ? std::chrono::steady_clock::now()
                          : std::chrono::steady_clock::time_point{}) {
        if (enabled) ::Eden::Performance::shader_miss_stage_active = &stages;
    }
    ColdShaderMissTrace(const ColdShaderMissTrace&) = delete;
    ColdShaderMissTrace& operator=(const ColdShaderMissTrace&) = delete;
    ~ColdShaderMissTrace() {
        if (enabled && ::Eden::Performance::shader_miss_stage_active == &stages)
            ::Eden::Performance::shader_miss_stage_active = previous;
    }
    void Complete(bool success) {
        if (!enabled) return;
        // Stop attributing before print I/O or subsequent cache work.
        if (::Eden::Performance::shader_miss_stage_active == &stages)
            ::Eden::Performance::shader_miss_stage_active = previous;
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - started).count();
        std::printf("EDEN_VULKAN_SHADER_MISS kind=%s key=%016llx retry=%u "
                    "success=%u cpu_ns=%llu env_ns=%llu pool_ns=%llu "
                    "cfg_ns=%llu ir_ns=%llu spirv_ns=%llu module_ns=%llu\n", kind,
                    static_cast<unsigned long long>(key_hash), unsigned(retry),
                    unsigned(success), static_cast<unsigned long long>(ns),
                    stages.env_ns, stages.pool_ns, stages.cfg_ns, stages.ir_ns,
                    stages.spirv_ns, stages.module_ns);
    }
};
// The normal LOG_ERROR shader exceptions are absent from quiet PS5 captures.
// One bounded sample per failed first-use translation makes the already
// recorded MISS key actionable; never instrument frame-time cache hits.
void ReportNativeShaderException(std::atomic<unsigned>& reported, const char* kind, u64 key,
                                 const std::exception& exception) noexcept {
    if (!::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed))
        return;
    // This cache lifetime owns its own bounded report budget. FC27 had 55
    // distinct failed graphics first uses; 24 process-global receipts were
    // insufficient even for one run and concealed the remaining causes.
    if (reported.fetch_add(1, std::memory_order_relaxed) >= 128) return;
    char reason[161]{};
    const char* message = exception.what();
    for (std::size_t i = 0; i < sizeof(reason) - 1 && message && message[i]; ++i) {
        const char c = message[i];
        reason[i] = c == '\n' || c == '\r' ? ' ' : c;
    }
    std::printf("EDEN_VULKAN_SHADER_REJECT kind=%s key=%016llx what=%s\n",
                kind, static_cast<unsigned long long>(key), reason);
}
#endif
#ifdef PS5_NATIVE
// Keep the OPTIONAL graphics optimizer away from foreground compute
// CFG/IR/SPIR-V translation, before the Vulkan driver worker is enqueued.
// Only runtime first-use translation participates; preloaded cache jobs do not.
struct ComputeTranslationPriorityScope {
    explicit ComputeTranslationPriorityScope(bool foreground_) : foreground{foreground_} {
        if (foreground) {
            pending_first_use_compute_builds.fetch_add(1, std::memory_order_release);
        }
    }
    ~ComputeTranslationPriorityScope() {
        if (foreground) {
            pending_first_use_compute_builds.fetch_sub(1, std::memory_order_release);
        }
    }
    bool foreground;
};
// This foreground reservation is published BEFORE the renderer translates
// cold graphics CFG/IR/SPIR-V and constructs shader modules. The normal
// graphics builder owns a second reservation from QueueWork to completion.
struct GraphicsTranslationPriorityScope {
    explicit GraphicsTranslationPriorityScope(bool foreground_) : foreground{foreground_} {
        if (foreground) {
            pending_first_use_graphics_builds.fetch_add(1, std::memory_order_release);
        }
    }
    ~GraphicsTranslationPriorityScope() {
        if (foreground) {
            pending_first_use_graphics_builds.fetch_sub(1, std::memory_order_release);
        }
    }
    GraphicsTranslationPriorityScope(const GraphicsTranslationPriorityScope&) = delete;
    GraphicsTranslationPriorityScope& operator=(const GraphicsTranslationPriorityScope&) = delete;
    bool foreground;
};
#endif
using Shader::Backend::SPIRV::EmitSPIRV;
using Shader::Maxwell::ConvertLegacyToGeneric;
using Shader::Maxwell::GenerateGeometryPassthrough;
using Shader::Maxwell::MergeDualVertexPrograms;
using Shader::Maxwell::TranslateProgram;
using VideoCommon::ComputeEnvironment;
using VideoCommon::FileEnvironment;
using VideoCommon::GenericEnvironment;
using VideoCommon::GraphicsEnvironment;

constexpr u32 CACHE_VERSION = 22;
constexpr size_t VULKAN_CACHE_FLUSH_PIPELINES = 128;
constexpr size_t VULKAN_CACHE_FLUSH_MIN_SECONDS = 30;
constexpr std::array<char, 8> VULKAN_CACHE_MAGIC_NUMBER{'y', 'u', 'z', 'u', 'v', 'k', 'c', 'h'};

#ifdef PS5_NATIVE
// ENCORE_DRIVER_CACHE_HEADER_BEGIN
// A driver blob is optional acceleration, distinct from the guest shader
// environment records. Limit temporary cache staging memory, not the
// driver's in-memory cache or the environment log.
constexpr size_t kNativeDriverCacheStagingLimit = 512ULL * 1024 * 1024;
constexpr size_t kNativeDriverCacheHeaderSize = 32;

bool NativeDriverCacheHeaderMatches(
    const std::array<unsigned char, kNativeDriverCacheHeaderSize>& header,
    const VkPhysicalDeviceProperties& properties) {
    // Vulkan header v1 is little-endian regardless of native struct packing.
    const auto u32_le = [&header](size_t offset) -> u32 {
        return static_cast<u32>(header[offset]) |
               (static_cast<u32>(header[offset + 1]) << 8) |
               (static_cast<u32>(header[offset + 2]) << 16) |
               (static_cast<u32>(header[offset + 3]) << 24);
    };
    return u32_le(0) == kNativeDriverCacheHeaderSize &&
           u32_le(4) == VK_PIPELINE_CACHE_HEADER_VERSION_ONE &&
           u32_le(8) == properties.vendorID &&
           u32_le(12) == properties.deviceID &&
           std::equal(header.begin() + 16, header.end(), properties.pipelineCacheUUID);
}
// ENCORE_DRIVER_CACHE_HEADER_END
#endif


template <typename Container>
auto MakeSpan(Container& container) {
    return std::span(container.data(), container.size());
}

Shader::OutputTopology MaxwellToOutputTopology(Maxwell::PrimitiveTopology topology) {
    switch (topology) {
    case Maxwell::PrimitiveTopology::Points:
        return Shader::OutputTopology::PointList;
    case Maxwell::PrimitiveTopology::LineStrip:
        return Shader::OutputTopology::LineStrip;
    default:
        return Shader::OutputTopology::TriangleStrip;
    }
}

Shader::CompareFunction MaxwellToCompareFunction(Maxwell::ComparisonOp comparison) {
    switch (comparison) {
    case Maxwell::ComparisonOp::Never_D3D:
    case Maxwell::ComparisonOp::Never_GL:
        return Shader::CompareFunction::Never;
    case Maxwell::ComparisonOp::Less_D3D:
    case Maxwell::ComparisonOp::Less_GL:
        return Shader::CompareFunction::Less;
    case Maxwell::ComparisonOp::Equal_D3D:
    case Maxwell::ComparisonOp::Equal_GL:
        return Shader::CompareFunction::Equal;
    case Maxwell::ComparisonOp::LessEqual_D3D:
    case Maxwell::ComparisonOp::LessEqual_GL:
        return Shader::CompareFunction::LessThanEqual;
    case Maxwell::ComparisonOp::Greater_D3D:
    case Maxwell::ComparisonOp::Greater_GL:
        return Shader::CompareFunction::Greater;
    case Maxwell::ComparisonOp::NotEqual_D3D:
    case Maxwell::ComparisonOp::NotEqual_GL:
        return Shader::CompareFunction::NotEqual;
    case Maxwell::ComparisonOp::GreaterEqual_D3D:
    case Maxwell::ComparisonOp::GreaterEqual_GL:
        return Shader::CompareFunction::GreaterThanEqual;
    case Maxwell::ComparisonOp::Always_D3D:
    case Maxwell::ComparisonOp::Always_GL:
        return Shader::CompareFunction::Always;
    }
    UNIMPLEMENTED_MSG("Unimplemented comparison op={}", comparison);
    return {};
}

Shader::AttributeType CastAttributeType(const FixedPipelineState::VertexAttribute& attr) {
    if (attr.enabled == 0) {
        return Shader::AttributeType::Disabled;
    }
    switch (attr.Type()) {
    case Maxwell::VertexAttribute::Type::UnusedEnumDoNotUseBecauseItWillGoAway:
        ASSERT_MSG(false, "Invalid vertex attribute type!");
        return Shader::AttributeType::Disabled;
    case Maxwell::VertexAttribute::Type::SNorm:
    case Maxwell::VertexAttribute::Type::UNorm:
    case Maxwell::VertexAttribute::Type::Float:
        return Shader::AttributeType::Float;
    case Maxwell::VertexAttribute::Type::SInt:
        return Shader::AttributeType::SignedInt;
    case Maxwell::VertexAttribute::Type::UInt:
        return Shader::AttributeType::UnsignedInt;
    case Maxwell::VertexAttribute::Type::UScaled:
        return Shader::AttributeType::UnsignedScaled;
    case Maxwell::VertexAttribute::Type::SScaled:
        return Shader::AttributeType::SignedScaled;
    }
    return Shader::AttributeType::Float;
}

Shader::AttributeType AttributeType(const FixedPipelineState& state, size_t index) {
    switch (state.DynamicAttributeType(index)) {
    case 0:
        return Shader::AttributeType::Disabled;
    case 1:
        return Shader::AttributeType::Float;
    case 2:
        return Shader::AttributeType::SignedInt;
    case 3:
        return Shader::AttributeType::UnsignedInt;
    }
    return Shader::AttributeType::Disabled;
}

Shader::RuntimeInfo MakeRuntimeInfo(std::span<const Shader::IR::Program> programs,
                                    const GraphicsPipelineCacheKey& key,
                                    const Shader::IR::Program& program,
                                    const Shader::IR::Program* previous_program,
                                    const Vulkan::Device& device) {
    Shader::RuntimeInfo info;
    if (previous_program) {
        info.previous_stage_stores = previous_program->info.stores;
        info.previous_stage_legacy_stores_mapping = previous_program->info.legacy_stores_mapping;
        if (previous_program->is_geometry_passthrough) {
            info.previous_stage_stores.mask |= previous_program->info.passthrough.mask;
        }
    } else {
        info.previous_stage_stores.mask.set();
    }
    if (previous_program && previous_program->stage == Shader::Stage::Mesh) {
        for (const u32 line : previous_program->mesh.primitive_lines) {
            const auto attribute{static_cast<Shader::IR::Attribute>(line)};
            if (Shader::IR::IsGeneric(attribute)) {
                info.per_primitive_generics.set(Shader::IR::GenericAttributeIndex(attribute));
            }
        }
    }
    const Shader::Stage stage{program.stage};
    const bool has_geometry{key.unique_hashes[4] != 0 && !programs[4].is_geometry_passthrough};
    const bool gl_ndc{key.state.ndc_minus_one_to_one != 0};
    const float point_size{std::bit_cast<float>(key.state.point_size)};
    switch (stage) {
    case Shader::Stage::VertexB:
        if (!has_geometry) {
            if (key.state.topology == Maxwell::PrimitiveTopology::Points) {
                info.fixed_state_point_size = point_size;
            }
            if (key.state.xfb_enabled) {
                if (device.IsExtTransformFeedbackSupported()) {
                    auto [varyings, count] =
                        VideoCommon::MakeTransformFeedbackVaryings(key.state.xfb_state);
                    info.xfb_varyings = varyings;
                    info.xfb_count = count;
                } else {
                    LOG_WARNING(Render_Vulkan, "XFB requested in pipeline key but device lacks VK_EXT_transform_feedback; ignoring XFB decorations");
                }
            }
            info.convert_depth_mode = gl_ndc;
        }
        if (key.state.dynamic_vertex_input) {
            for (size_t index = 0; index < Maxwell::NumVertexAttributes; ++index) {
                info.generic_input_types[index] = AttributeType(key.state, index);
            }
        } else {
            std::ranges::transform(key.state.attributes, info.generic_input_types.begin(),
                                   &CastAttributeType);
        }
        break;
    case Shader::Stage::TessellationEval:
        info.tess_clockwise = key.state.tessellation_clockwise != 0;
        info.tess_primitive = [&key] {
            const u32 raw{key.state.tessellation_primitive.Value()};
            switch (static_cast<Maxwell::Tessellation::DomainType>(raw)) {
            case Maxwell::Tessellation::DomainType::Isolines:
                return Shader::TessPrimitive::Isolines;
            case Maxwell::Tessellation::DomainType::Triangles:
                return Shader::TessPrimitive::Triangles;
            case Maxwell::Tessellation::DomainType::Quads:
                return Shader::TessPrimitive::Quads;
            }
            ASSERT(false);
            return Shader::TessPrimitive::Triangles;
        }();
        info.tess_spacing = [&] {
            const u32 raw{key.state.tessellation_spacing};
            switch (static_cast<Maxwell::Tessellation::Spacing>(raw)) {
            case Maxwell::Tessellation::Spacing::Integer:
                return Shader::TessSpacing::Equal;
            case Maxwell::Tessellation::Spacing::FractionalOdd:
                return Shader::TessSpacing::FractionalOdd;
            case Maxwell::Tessellation::Spacing::FractionalEven:
                return Shader::TessSpacing::FractionalEven;
            }
            ASSERT(false);
            return Shader::TessSpacing::Equal;
        }();
        break;
    case Shader::Stage::Mesh:
        if (program.mesh.topology == 0) {
            info.fixed_state_point_size = point_size;
        }
        info.convert_depth_mode = gl_ndc;
        break;
    case Shader::Stage::Geometry:
        if (program.output_topology == Shader::OutputTopology::PointList) {
            info.fixed_state_point_size = point_size;
        }
        if (key.state.xfb_enabled != 0) {
            if (device.IsExtTransformFeedbackSupported()) {
                auto [varyings, count] =
                    VideoCommon::MakeTransformFeedbackVaryings(key.state.xfb_state);
                info.xfb_varyings = varyings;
                info.xfb_count = count;
            } else {
                LOG_WARNING(Render_Vulkan, "XFB requested in pipeline key but device lacks VK_EXT_transform_feedback; ignoring XFB decorations");
            }
        }
        info.convert_depth_mode = gl_ndc;
        break;
    case Shader::Stage::Fragment: {
        info.alpha_test_func = MaxwellToCompareFunction(
            key.state.UnpackComparisonOp(key.state.alpha_test_func.Value()));
        info.alpha_test_reference = std::bit_cast<float>(key.state.alpha_test_ref);

        info.dual_source_blend = key.state.attachment0_dual_source_blend != 0;

        // Vulkan requires signed/unsigned fragment outputs to match the
        // attachment's numeric class. Previously this was enabled only on
        // MoltenVK: native PS5 RADV would emit floats for integer targets,
        // making color writes poison/undefined (Vulkan shader interfaces).
        // Keep the existing desktop policy; fix the PS5 renderer's ABI.
        const bool require_typed_fragment_outputs =
#ifdef PS5_NATIVE
            true;
#else
            device.IsMoltenVK();
#endif
        if (require_typed_fragment_outputs) {
            for (size_t i = 0; i < 8; ++i) {
                const auto format = static_cast<Tegra::RenderTargetFormat>(key.state.color_formats[i]);
                // Unused color slots are encoded as RenderTargetFormat::NONE.
                // They have no attachment whose numeric class needs decoding.
                // Avoid the generic surface fallback/log and preserve the
                // historical default Float type, matching Lichii's path.
                if (format == Tegra::RenderTargetFormat::NONE) {
                    info.color_output_types[i] = Shader::AttributeType::Float;
                    continue;
                }
                const auto pixel_format = VideoCore::Surface::PixelFormatFromRenderTargetFormat(format);
                if (VideoCore::Surface::IsPixelFormatInteger(pixel_format)) {
                    if (VideoCore::Surface::IsPixelFormatSignedInteger(pixel_format)) {
                        info.color_output_types[i] = Shader::AttributeType::SignedInt;
                    } else {
                        info.color_output_types[i] = Shader::AttributeType::UnsignedInt;
                    }
                } else {
                    info.color_output_types[i] = Shader::AttributeType::Float;
                }
            }
        }
        break;
    }
    default:
        break;
    }
    switch (key.state.topology) {
    case Maxwell::PrimitiveTopology::Points:
        info.input_topology = Shader::InputTopology::Points;
        break;
    case Maxwell::PrimitiveTopology::Lines:
    case Maxwell::PrimitiveTopology::LineLoop:
    case Maxwell::PrimitiveTopology::LineStrip:
        info.input_topology = Shader::InputTopology::Lines;
        break;
    case Maxwell::PrimitiveTopology::Triangles:
    case Maxwell::PrimitiveTopology::TriangleStrip:
    case Maxwell::PrimitiveTopology::TriangleFan:
    case Maxwell::PrimitiveTopology::Quads:
    case Maxwell::PrimitiveTopology::QuadStrip:
    case Maxwell::PrimitiveTopology::Polygon:
    case Maxwell::PrimitiveTopology::Patches:
        info.input_topology = Shader::InputTopology::Triangles;
        break;
    case Maxwell::PrimitiveTopology::LinesAdjacency:
    case Maxwell::PrimitiveTopology::LineStripAdjacency:
        info.input_topology = Shader::InputTopology::LinesAdjacency;
        break;
    case Maxwell::PrimitiveTopology::TrianglesAdjacency:
    case Maxwell::PrimitiveTopology::TriangleStripAdjacency:
        info.input_topology = Shader::InputTopology::TrianglesAdjacency;
        break;
    }
    info.force_early_z = key.state.early_z != 0;
    info.y_negate = key.state.y_negate != 0;
    return info;
}

size_t GetTotalPipelineWorkers() {
    const size_t max_core_threads =
        std::max<size_t>(static_cast<size_t>(std::thread::hardware_concurrency()), 2ULL) - 1ULL;
#ifdef __ANDROID__
    const int configured = AndroidSettings::values.pipeline_worker_count.GetValue();
    const int clamped = std::clamp(configured, 2, 8);
    const size_t desired = static_cast<size_t>(clamped);
    if (desired == 0) {
        return 1ULL;
    }
    return std::min(max_core_threads, desired);
#else
#ifdef PS5_NATIVE
    const size_t reported = std::max<size_t>(static_cast<size_t>(std::thread::hardware_concurrency()), 2ULL);
    cpuset_t allowed{};
    const int affinity_rc = cpuset_getaffinity(CPU_LEVEL_WHICH, CPU_WHICH_TID, -1, 8, &allowed);
    size_t available = 0;
    std::uint64_t allowed_mask = 0;
    if (affinity_rc == 0) {
        for (unsigned cpu = 0; cpu < 64; ++cpu) {
            if (CPU_ISSET(cpu, &allowed)) {
                ++available;
                allowed_mask |= std::uint64_t{1} << cpu;
            }
        }
    }
    // Reserve only what is REALLY shared with guest/GPU workers in the
    // CURRENT thread's allowed mask. The masked-off primaries have already
    // been excluded by SetSecondaryPlacement: do NOT subtract them again.
    // The kernel's confirmed affinity is authoritative. C++ hardware_concurrency()
    // is only a hint: on constrained firmware it can under-report the CPUs
    // actually granted to this thread and silently starve shader compilers.
    // Never borrow CPUs outside the read-back allowed mask.
    const size_t schedulable = available ? available : std::min<size_t>(reported, 4);
    const std::uint64_t primary_mask = ::Eden::Performance::PinnedWorkerMask();
    size_t primary_in_mask = 0;
    if (affinity_rc == 0 && primary_mask) {
        for (unsigned cpu = 0; cpu < 64; ++cpu)
            if (CPU_ISSET(cpu, &allowed) && (primary_mask & (std::uint64_t{1} << cpu)))
                ++primary_in_mask;
    }
    // A logical-only dev A/B trial may have already pinned the SHADER
    // parent to a kernel-verified secondary mask. It is then wrong to
    // subtract the seven primary CPU/GPU services AGAIN. Do not equate
    // this proof of LOGICAL nonoverlap with physical/SMT core identity.
    const std::uint64_t secondary_mask = ::Eden::Performance::VerifiedSecondaryPlacementMask();
    const bool secondary_isolated = affinity_rc == 0 && allowed_mask != 0 &&
        secondary_mask != 0 && (allowed_mask & ~secondary_mask) == 0;
    constexpr size_t secondary_headroom = 2;
    constexpr size_t unverified_reserved = 7;
    constexpr size_t max_pipeline_workers = 6;
    const size_t reserved = affinity_rc == 0 && primary_mask ?
        primary_in_mask + secondary_headroom :
        secondary_isolated ? secondary_headroom : unverified_reserved;
    const size_t spare = schedulable > reserved ? schedulable - reserved : 0ULL;
    const size_t selected = std::max<size_t>(1ULL, std::min(spare, max_pipeline_workers));
    std::printf("EDEN_PS5_SHADER_WORKERS reported=%zu available=%zu workers=%zu "
                "reserved=%zu primary_in_mask=%zu physical_verified=%u logical_isolated=%u affinity_rc=%d "
                "allowed_mask=0x%llx primary_mask=0x%llx secondary_mask=0x%llx\n",
                reported, available, selected, reserved, primary_in_mask,
                unsigned(primary_mask != 0), unsigned(secondary_isolated), affinity_rc,
                static_cast<unsigned long long>(allowed_mask),
                static_cast<unsigned long long>(primary_mask),
                static_cast<unsigned long long>(secondary_mask));
    return selected;
#else
    return max_core_threads;
#endif
#endif
}

} // Anonymous namespace

size_t ComputePipelineCacheKey::Hash() const noexcept {
    const u64 hash = Common::CityHash64(reinterpret_cast<const char*>(this), sizeof *this);
    return static_cast<size_t>(hash);
}

bool ComputePipelineCacheKey::operator==(const ComputePipelineCacheKey& rhs) const noexcept {
    return std::memcmp(&rhs, this, sizeof *this) == 0;
}

size_t GraphicsPipelineCacheKey::Hash() const noexcept {
    const u64 hash = Common::CityHash64(reinterpret_cast<const char*>(this), Size());
    return static_cast<size_t>(hash);
}

bool GraphicsPipelineCacheKey::operator==(const GraphicsPipelineCacheKey& rhs) const noexcept {
    return std::memcmp(&rhs, this, Size()) == 0;
}

#ifdef PS5_NATIVE
namespace {
[[nodiscard]] std::optional<NativeComputeCompileSettings>
CaptureNativeComputeCompileSettings() noexcept {
    try {
        NativeComputeCompileSettings settings;
        settings.disable_loop_safety_checks =
            Settings::values.disable_shader_loop_safety_checks.GetValue();
        settings.renderer_debug = Settings::values.renderer_debug.GetValue();
        settings.rescale_hack = Settings::values.rescale_hack.GetValue();
        const auto& resolution = Settings::values.resolution_info;
        settings.resolution_up_scale = resolution.up_scale;
        settings.resolution_down_shift = resolution.down_shift;
        settings.resolution_up_factor_bits =
            std::bit_cast<u32>(resolution.up_factor);
        settings.resolution_down_factor_bits =
            std::bit_cast<u32>(resolution.down_factor);
        settings.resolution_active = resolution.active;
        return settings;
    } catch (...) {
        return std::nullopt;
    }
}

// Sparse counters keep console diagnostics bounded without changing the
// compile, cache or validation path.
void LogNativeComputeCompileCache(std::atomic<u32>& counter, const char* event,
                                  const char* reason) noexcept {
    const u32 n = counter.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 16 || (n & (n - 1)) == 0) {
        std::fprintf(stderr,
                     "EDEN_NS2_COMPUTE_COMPILE_CACHE count=%u event=%s reason=%s\n",
                     n, event, reason);
        std::fflush(stderr);
    }
}

[[nodiscard]] const char* NativeComputeLookupMissReason(
    NativeComputeCacheLookup lookup) noexcept {
    switch (lookup) {
    case NativeComputeCacheLookup::KeyMismatch:
        return "key";
    case NativeComputeCacheLookup::ReplayMismatch:
        return "replay";
    case NativeComputeCacheLookup::CaptureFailed:
        return "scalar_capture";
    case NativeComputeCacheLookup::Hit:
        break;
    }
    return "unknown";
}

[[nodiscard]] const char* NativeComputeStoreFailureReason(
    NativeComputeCacheStore store) noexcept {
    switch (store) {
    case NativeComputeCacheStore::TraceInvalid:
        return "trace_invalid";
    case NativeComputeCacheStore::TooLarge:
        return "too_large";
    case NativeComputeCacheStore::CaptureFailed:
        return "scalar_capture";
    case NativeComputeCacheStore::Stored:
        break;
    }
    return "unknown";
}

// Sparse graphics cache counters: one bounded line per event at the first
// 16 occurrences and at every power of two. They never alter cache state.
void LogNativeGraphicsPipelineCache(std::atomic<u32>& counter,
                                    const char* event) noexcept {
    const u32 n = counter.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 16 || (n & (n - 1)) == 0) {
        std::fprintf(stderr,
                     "EDEN_NS2_GRAPHICS_PIPELINE_CACHE count=%u event=%s\n",
                     n, event);
        std::fflush(stderr);
    }
}

void LogNativeGraphicsTranslationCache(
    std::atomic<u32>& counter,
    const Shader::Ampere::NativeTranslationCache& cache) noexcept {
    const u32 n = counter.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n > 16 && (n & (n - 1)) != 0) return;
    try {
        const auto stats = cache.Stats();
        std::fprintf(stderr,
                     "EDEN_NS2_GRAPHICS_TRANSLATION_CACHE count=%u hits=%llu "
                     "misses=%llu translations=%llu rejected=%llu "
                     "negative_hits=%llu evictions=%llu invalidations=%llu "
                     "invalidated_translations=%llu entries=%llu bytes=%llu\n",
                     n, static_cast<unsigned long long>(stats.hits),
                     static_cast<unsigned long long>(stats.misses),
                     static_cast<unsigned long long>(stats.translations),
                     static_cast<unsigned long long>(stats.rejected),
                     static_cast<unsigned long long>(stats.negative_hits),
                     static_cast<unsigned long long>(stats.evictions),
                     static_cast<unsigned long long>(stats.invalidations),
                     static_cast<unsigned long long>(
                         stats.invalidated_translations),
                     static_cast<unsigned long long>(stats.entries),
                     static_cast<unsigned long long>(stats.bytes));
        std::fflush(stderr);
    } catch (...) {
        // Diagnostics must never reject a valid graphics draw.
    }
}
} // Anonymous namespace
#endif

PipelineCache::PipelineCache(Tegra::MaxwellDeviceMemoryManager& device_memory_,
                             const Device& device_, Scheduler& scheduler_,
                             DescriptorPool& descriptor_pool_,
                             GuestDescriptorQueue& guest_descriptor_queue_,
                             DescriptorBufferRing& descriptor_buffer_ring_,
                             RenderPassCache& render_pass_cache_, BufferCache& buffer_cache_,
                             TextureCache& texture_cache_, VideoCore::ShaderNotify& shader_notify_)
    : VideoCommon::ShaderCache{device_memory_}, device{device_}, scheduler{scheduler_},
      descriptor_pool{descriptor_pool_}, guest_descriptor_queue{guest_descriptor_queue_},
      descriptor_buffer_ring{descriptor_buffer_ring_},
      render_pass_cache{render_pass_cache_}, buffer_cache{buffer_cache_},
      texture_cache{texture_cache_}, shader_notify{shader_notify_},
      use_asynchronous_shaders{Settings::values.use_asynchronous_shaders.GetValue()},
      use_vulkan_pipeline_cache{Settings::values.use_vulkan_driver_pipeline_cache.GetValue()},
#ifdef PS5_NATIVE
      shader_translation_workers(2, "VkShaderTranslate"),
#endif
      workers(DriverPipelineWorkerCount(device.HasBrokenParallelShaderCompiling(),
                                        device.IsAmdLegacyGcn(), GetTotalPipelineWorkers()),
              "VkPipelineBuilder", {}, Common::ThreadPlacement::Background),
      serialization_thread(1, "VkPipelineSerialization", {},
                           Common::ThreadPlacement::Background) {
    const auto& float_control{device.FloatControlProperties()};
    const VkDriverId driver_id{device.GetDriverID()};
    const VkShaderStageFlags subgroup_stages{device.GetSubgroupSupportedStages()};
    const auto subgroup_stage_bit{[subgroup_stages](VkShaderStageFlags flag, Shader::Stage stage) {
        return (subgroup_stages & flag) != 0 ? (1u << static_cast<u32>(stage)) : 0u;
    }};
    u32 supported_subgroup_stages{
        subgroup_stage_bit(VK_SHADER_STAGE_VERTEX_BIT, Shader::Stage::VertexA) |
        subgroup_stage_bit(VK_SHADER_STAGE_VERTEX_BIT, Shader::Stage::VertexB) |
        subgroup_stage_bit(VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT,
                           Shader::Stage::TessellationControl) |
        subgroup_stage_bit(VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
                           Shader::Stage::TessellationEval) |
        subgroup_stage_bit(VK_SHADER_STAGE_GEOMETRY_BIT, Shader::Stage::Geometry) |
        subgroup_stage_bit(VK_SHADER_STAGE_FRAGMENT_BIT, Shader::Stage::Fragment) |
        subgroup_stage_bit(VK_SHADER_STAGE_COMPUTE_BIT, Shader::Stage::Compute) |
        subgroup_stage_bit(VK_SHADER_STAGE_TASK_BIT_EXT, Shader::Stage::Task) |
        subgroup_stage_bit(VK_SHADER_STAGE_MESH_BIT_EXT, Shader::Stage::Mesh)};
    // Qualcomm Turnip advertises geometry subgroups that cannot safely
    // execute guest geometry warp operations. RDNA2/RADV keeps device caps.
    if (driver_id == VK_DRIVER_ID_MESA_TURNIP) {
        supported_subgroup_stages &= ~(1u << static_cast<u32>(Shader::Stage::Geometry));
    }
    profile = Shader::Profile{
        .supported_spirv = device.SupportedSpirvVersion(),
        .unified_descriptor_binding = true,
        .support_descriptor_aliasing = device.IsDescriptorAliasingSupported(),
        .support_int8 = device.IsInt8Supported(),
        .support_uniform_and_storage_buffer_8bit =
            device.IsUniformAndStorageBuffer8BitAccessSupported(),
        .support_storage_buffer_8bit = device.IsStorageBuffer8BitAccessSupported(),
        .support_int16 = device.IsShaderInt16Supported(),
        .support_uniform_and_storage_buffer_16bit =
            device.IsUniformAndStorageBuffer16BitAccessSupported(),
        .support_storage_buffer_16bit = device.IsStorageBuffer16BitAccessSupported(),
        .support_int64 = device.IsShaderInt64Supported(),
        .support_vertex_instance_id = false,
        .support_float_controls = device.IsKhrShaderFloatControlsSupported(),
        .support_separate_denorm_behavior =
            float_control.denormBehaviorIndependence == VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_ALL,
        .support_separate_rounding_mode =
            float_control.roundingModeIndependence == VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_ALL,
        .support_fp16_denorm_preserve = float_control.shaderDenormPreserveFloat16 != VK_FALSE,
        .support_fp32_denorm_preserve = float_control.shaderDenormPreserveFloat32 != VK_FALSE,
        .support_fp16_denorm_flush = float_control.shaderDenormFlushToZeroFloat16 != VK_FALSE,
        .support_fp32_denorm_flush = float_control.shaderDenormFlushToZeroFloat32 != VK_FALSE,
        .support_fp16_signed_zero_nan_preserve =
            float_control.shaderSignedZeroInfNanPreserveFloat16 != VK_FALSE,
        .support_fp32_signed_zero_nan_preserve =
            float_control.shaderSignedZeroInfNanPreserveFloat32 != VK_FALSE,
        .support_fp64_signed_zero_nan_preserve =
            float_control.shaderSignedZeroInfNanPreserveFloat64 != VK_FALSE,
        .support_explicit_workgroup_layout = device.IsKhrWorkgroupMemoryExplicitLayoutSupported(),
        .support_workgroup_layout_8bit_access =
            device.IsWorkgroupMemoryExplicitLayout8BitAccessSupported(),
        .support_workgroup_layout_16bit_access =
            device.IsWorkgroupMemoryExplicitLayout16BitAccessSupported(),
        .support_shader_quad_control = device.IsKhrShaderQuadControlSupported(),
        .support_quad_shuffles = device.IsSubgroupFeatureSupported(VK_SUBGROUP_FEATURE_QUAD_BIT),
        .support_vote = device.IsSubgroupFeatureSupported(VK_SUBGROUP_FEATURE_VOTE_BIT),
        .support_shuffle_relative =
            device.IsSubgroupFeatureSupported(VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT),
        .supported_subgroup_stages = supported_subgroup_stages,
        .support_viewport_index_layer_non_geometry =
            device.IsExtShaderViewportIndexLayerSupported(),
        .support_viewport_mask = device.IsNvViewportArray2Supported(),
        .support_typeless_image_loads = device.IsFormatlessImageLoadSupported(),
        .support_demote_to_helper_invocation =
            device.IsExtShaderDemoteToHelperInvocationSupported(),
        .support_int64_atomics = device.IsExtShaderAtomicInt64Supported(),
        .support_shared_int64_atomics = device.IsSharedInt64AtomicsSupported(),
        .support_derivative_control = true,
        .support_geometry_shader_passthrough = device.IsNvGeometryShaderPassthroughSupported(),
        .support_native_ndc = device.IsExtDepthClipControlSupported(),
        .support_scaled_attributes = !device.MustEmulateScaledFormats(),
        .support_multi_viewport = device.SupportsMultiViewport(),
        .support_geometry_streams = device.AreTransformFeedbackGeometryStreamsSupported(),
        .support_sampled_image_array_nonuniform_indexing =
            device.IsSampledImageArrayNonUniformIndexingSupported(),
        .support_storage_image_array_nonuniform_indexing =
            device.IsStorageImageArrayNonUniformIndexingSupported(),
        .support_uniform_texel_buffer_array_nonuniform_indexing =
            device.IsUniformTexelBufferArrayNonUniformIndexingSupported(),
        .support_storage_texel_buffer_array_nonuniform_indexing =
            device.IsStorageTexelBufferArrayNonUniformIndexingSupported(),

        .warp_size_potentially_larger_than_guest = device.IsWarpSizePotentiallyBiggerThanGuest(),

        .lower_left_origin_mode = false,
        .need_declared_frag_colors = false,
        .need_gather_subpixel_offset = driver_id == VK_DRIVER_ID_AMD_PROPRIETARY ||
                                       driver_id == VK_DRIVER_ID_AMD_OPEN_SOURCE ||
                                       driver_id == VK_DRIVER_ID_MESA_RADV ||
                                       driver_id == VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS ||
                                       driver_id == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA,

        .has_broken_spirv_clamp = driver_id == VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS,
        .has_broken_spirv_position_input = driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY,
        .has_broken_unsigned_image_offsets = false,
        .has_broken_signed_operations = false,
        .has_broken_fp16_float_controls = driver_id == VK_DRIVER_ID_NVIDIA_PROPRIETARY,
        .has_broken_fp32_denorm_flush = driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY,
        .ignore_nan_fp_comparisons = false,
        .has_broken_spirv_subgroup_mask_vector_extract_dynamic =
            driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY &&
            device.GetDriverVersion() < VK_MAKE_VERSION(512, 672, 0),
        .has_broken_spirv_subgroup_shuffle = driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY,
        .max_subgroup_size = device.GetMaxSubgroupSize(),
        .has_broken_robust =
            device.IsNvidia() && device.GetNvidiaArch() <= NvidiaArchitecture::Arch_Pascal,
        .min_ssbo_alignment = device.GetStorageBufferAlignment(),
        .max_user_clip_distances = device.GetMaxUserClipDistances()
    };

    host_info = Shader::HostTranslateInfo{
        .min_ssbo_alignment = device.GetStorageBufferAlignment(),
        .max_per_stage_descriptor_sampled_images = device.GetMaxPerStageDescriptorSampledImages(),
        .max_per_stage_descriptor_samplers = device.GetMaxPerStageDescriptorSamplers(),
        .max_per_stage_descriptor_storage_buffers = device.GetMaxPerStageDescriptorStorageBuffers(),
        .max_per_stage_resources = device.GetMaxPerStageResources(),
        .max_descriptor_set_samplers = device.GetMaxDescriptorSetSamplers(),
        .max_descriptor_set_uniform_buffers = device.GetMaxDescriptorSetUniformBuffers(),
        .max_descriptor_set_uniform_buffers_dynamic = device.GetMaxDescriptorSetUniformBuffersDynamic(),
        .max_descriptor_set_storage_buffers = device.GetMaxDescriptorSetStorageBuffers(),
        .max_descriptor_set_storage_buffers_dynamic = device.GetMaxDescriptorSetStorageBuffersDynamic(),
        .max_descriptor_set_sampled_images = device.GetMaxDescriptorSetSampledImages(),
        .max_descriptor_set_storage_images = device.GetMaxDescriptorSetStorageImages(),
        .max_descriptor_set_input_attachements = device.GetMaxDescriptorSetInputAttachments(),
        .support_float64 = device.IsFloat64Supported(),
        .support_float16 = device.IsFloat16Supported(),
        .support_int64 = device.IsShaderInt64Supported(),
        .needs_demote_reorder = driver_id == VK_DRIVER_ID_AMD_PROPRIETARY ||
                                driver_id == VK_DRIVER_ID_AMD_OPEN_SOURCE ||
                                driver_id == VK_DRIVER_ID_SAMSUNG_PROPRIETARY,
        .support_snorm_render_buffer = true,
        .support_viewport_index_layer = device.IsExtShaderViewportIndexLayerSupported(),
        .support_viewport_mask = device.IsNvViewportArray2Supported(),
        .support_geometry_shader_passthrough = device.IsNvGeometryShaderPassthroughSupported(),
        .support_conditional_barrier = device.SupportsConditionalBarriers(),
        .single_lane_geometry_subgroups =
            !profile.SupportsSubgroupStage(Shader::Stage::Geometry),
        .support_attribute_texture_handle = true,
    };
    host_info.ApplyDescriptorLimitPolicy();

    if (device.GetMaxVertexInputAttributes() < Maxwell::NumVertexAttributes) {
        LOG_WARNING(Render_Vulkan, "maxVertexInputAttributes is too low: {} < {}",
                    device.GetMaxVertexInputAttributes(), Maxwell::NumVertexAttributes);
    }
    if (device.GetMaxVertexInputBindings() < Maxwell::NumVertexArrays) {
        LOG_WARNING(Render_Vulkan, "maxVertexInputBindings is too low: {} < {}",
                    device.GetMaxVertexInputBindings(), Maxwell::NumVertexArrays);
    }

    LOG_INFO(Render_Vulkan, "DynamicState setting value: {}", u32(Settings::values.dyna_state.GetValue()));

    dynamic_features = {};
    dynamic_features.driver_id = device.GetDriverID();
    dynamic_features.driver_version = device.GetDriverVersion();

    // User granularity enforced in vulkan_device.cpp switch statement:
    //   Level 0: Core Dynamic States only
    //   Level 1: Core + EDS1
    //   Level 2: Core + EDS1 + EDS2 (accumulative)
    //   Level 3: Core + EDS1 + EDS2 + EDS3 (accumulative)
    // Here we only verify if extensions were successfully loaded by the device

    dynamic_features.has_extended_dynamic_state =
        device.IsExtExtendedDynamicStateSupported();

    dynamic_features.has_extended_dynamic_state_2 =
        device.IsExtExtendedDynamicState2Supported();
    dynamic_features.has_extended_dynamic_state_2_logic_op =
        device.IsExtExtendedDynamicState2ExtrasSupported();
    dynamic_features.has_extended_dynamic_state_2_patch_control_points = false;

    dynamic_features.has_extended_dynamic_state_3_blend =
        device.IsExtExtendedDynamicState3BlendingSupported();
    dynamic_features.has_extended_dynamic_state_3_enables =
        device.IsExtExtendedDynamicState3EnablesSupported();
    dynamic_features.has_color_write_enable =
        device.IsExtColorWriteEnableSupported();
    dynamic_features.has_dynamic_state3_depth_clamp_enable =
        dynamic_features.has_extended_dynamic_state_3_enables &&
        device.SupportsDynamicState3DepthClampEnable();
    dynamic_features.has_depth_clip_enable = device.IsExtDepthClipEnableSupported();
    dynamic_features.has_dynamic_state3_logic_op_enable =
        dynamic_features.has_extended_dynamic_state_3_enables &&
        device.SupportsDynamicState3LogicOpEnable();
    dynamic_features.has_dynamic_state3_line_stipple_enable =
        dynamic_features.has_extended_dynamic_state_3_enables &&
        device.SupportsDynamicState3LineStippleEnable();

    // VIDS: Independent toggle (not affected by dyna_state levels)
    dynamic_features.has_dynamic_vertex_input =
        device.IsExtVertexInputDynamicStateSupported() &&
        Settings::values.vertex_input_dynamic_state.GetValue();

    dynamic_features.has_provoking_vertex = device.IsExtProvokingVertexSupported();
    dynamic_features.has_provoking_vertex_first_mode =
        device.SupportsProvokingVertexFirstMode();
    dynamic_features.has_provoking_vertex_last_mode =
        device.SupportsProvokingVertexLastMode();
    dynamic_features.has_provoking_vertex_tf_preserve =
        device.SupportsTransformFeedbackProvokingVertexPreservation();
    if (Eden::Performance::vulkan_cost_enabled.load(std::memory_order_relaxed))
        std::printf("EDEN_VULKAN_DYNAMIC blend=%u enables=%u vertex=%u\n",
                    unsigned(dynamic_features.has_extended_dynamic_state_3_blend),
                    unsigned(dynamic_features.has_extended_dynamic_state_3_enables),
                    unsigned(dynamic_features.has_dynamic_vertex_input));
}

namespace {
void EdenResetStaticVertexInputBinding() noexcept;
} // namespace

PipelineCache::~PipelineCache() {
    EdenResetStaticVertexInputBinding();
#ifdef PS5_NATIVE
    // Lichii 499e2e4: queued builders capture pipeline objects by pointer.
    // Drain them while the cache still owns every pipeline; otherwise member
    // destruction can race a late builder during title teardown.
    workers.WaitForRequests();
    // Optional optimized builds use a separate worker and borrow the live
    // VkPipelineCache. Its member is destroyed before graphics_cache.
    // Cancel the entire backlog first, then join each in its destructor
    // while the driver cache and other pipeline dependencies are still alive.
    for (auto& [key, pipeline] : graphics_cache) {
        if (pipeline) pipeline->CancelOptionalOptimization();
    }
    graphics_cache.clear();
    current_pipeline = nullptr;
    // First-use shader environments are serialized on this worker. Let all
    // accepted writes finish before destroying the worker and VkPipelineCache,
    // or a later launch re-translates shaders that were never persisted.
    // These are shutdown-only drains, never waits in the draw hot path.
    serialization_thread.WaitForRequests();
#endif
    if (use_vulkan_pipeline_cache && !vulkan_pipeline_cache_filename.empty()) {
        SerializeVulkanPipelineCache(vulkan_pipeline_cache_filename, vulkan_pipeline_cache,
                                     CACHE_VERSION);
    }
}

namespace {
std::mutex eden_attributeless_mutex;
using EdenVertexIdentity = std::array<u64, 2>;
std::set<EdenVertexIdentity> eden_attributeless_vertex;
std::atomic<u32> eden_attributeless_generation{0};
bool eden_static_vertex_input_bound = false;

void EdenResetStaticVertexInputBinding() noexcept {
    eden_static_vertex_input_bound = false;
}

void EdenRecordAttributeless(EdenVertexIdentity vertex_hash, const Shader::Info& info) {
    for (size_t index = 0; index < Shader::IR::NUM_GENERICS; ++index) {
        if (info.loads.Generic(index)) {
            return;
        }
    }
    std::scoped_lock lock{eden_attributeless_mutex};
    if (eden_attributeless_vertex.insert(vertex_hash).second) {
        eden_attributeless_generation.fetch_add(1, std::memory_order_release);
    }
}

// GPU thread: whether the vertex shader reads no attribute, as far as built pipelines tell.
bool EdenAttributeless(EdenVertexIdentity vertex_hash) {
    // The GPU thread owns this fixed 64-entry memo; builder threads publish
    // updates through the generation. Four-way sets prevent colliding vertex
    // shaders (especially alternating HUD/world keys) from taking the global
    // shader-set mutex on every draw. No allocation or lock on a cache hit.
    struct Lookup {
        EdenVertexIdentity hash{};
        u32 generation = ~0u;
        bool result = false;
    };
    struct Bucket {
        std::array<Lookup, 4> ways{};
        unsigned next_slot{};
    };
    static thread_local std::array<Bucket, 16> buckets{};
    // Same vertex shader across successive draws: skip bucket hashing,
    // four-way probes and even the epoch load for proven positive keys.
    // The builder-owned set only inserts; negative results must be
    // invalidated by a newly published generation.
    static thread_local Lookup last{};
    if (last.result && last.hash == vertex_hash) return true;
    const u32 generation = eden_attributeless_generation.load(std::memory_order_acquire);
    if (!last.result && last.hash == vertex_hash && last.generation == generation)
        return false;
    auto& bucket = buckets[(vertex_hash[0] ^ std::rotl(vertex_hash[1], 11)) &
                           (buckets.size() - 1)];
    for (const auto& lookup : bucket.ways) {
        // The builder-owned set only INSERTS attributeless shader keys.
        // A proven positive therefore remains valid across unrelated new
        // shader publications. Negatives still require the current epoch.
        if (lookup.hash == vertex_hash &&
            (lookup.result || lookup.generation == generation)) {
            last = lookup;
            return lookup.result;
        }
    }
    const std::scoped_lock lock{eden_attributeless_mutex};
    const bool result = eden_attributeless_vertex.contains(vertex_hash);
    auto& lookup = bucket.ways[bucket.next_slot];
    lookup.hash = vertex_hash;
    lookup.result = result;
    lookup.generation = generation;
    bucket.next_slot = (bucket.next_slot + 1) & (bucket.ways.size() - 1);
    last = lookup;
    return result;
}

// A static key without attributes (what the loader takes back from the disk cache).
bool EdenAttributelessStaticKey(const FixedPipelineState& state) {
    return state.dynamic_vertex_input == 0 &&
           std::ranges::none_of(state.attributes,
                                [](const auto& attribute) { return attribute.raw != 0; });
}
} // Anonymous namespace

GraphicsPipeline* PipelineCache::CurrentGraphicsPipeline() {
    return CurrentGraphicsPipelineForMsaa(VK_SAMPLE_COUNT_1_BIT);
}

GraphicsPipeline* PipelineCache::CurrentGraphicsPipelineForMsaa(
    VkSampleCountFlagBits requested_samples) {
#ifdef PS5_NATIVE
    static std::atomic<u32> call_logs{};
    static std::atomic<u32> next_logs{};
    static std::atomic<u32> translation_logs{};
    LogNativeGraphicsPipelineCache(call_logs, "call");
    // A real 0xC797 GPU bind, never title/firmware heuristics, chooses the
    // native 128-bit shader reader. RefreshStages interprets 64-bit Maxwell
    // words and must NOT touch an authenticated Ampere graphics channel.
    const auto native_ticket =
        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
            .CaptureGraphicsTicket(maxwell3d);
    const bool native = native_ticket.has_value();
    const auto graphics_reject = [&](const char* reason, u32 stage, u64 address,
                                     u32 status, u32 image_status, u32 lowering,
                                     u32 failed_offset, u32 first_error,
                                     bool has_key, bool current, u32 mask,
                                     const std::array<u32, 4>* instruction) {
        static std::atomic<u32> rejects{};
        const auto n = rejects.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 16 || (n & (n - 1)) == 0) {
            const std::array<u32, 4> words =
                instruction ? *instruction : std::array<u32, 4>{};
            std::fprintf(stderr,
                "EDEN_NS2_GRAPHICS_REJECT count=%u reason=%s stage=%u "
                "address=%016llx status=%u image=%u lowering=%u failed=%u "
                "first=%u key=%u current=%u mask=%02x mesh=%u instr=%u "
                "opcode=%03x words=%08x,%08x,%08x,%08x\n",
                n, reason, stage, static_cast<unsigned long long>(address),
                status, image_status, lowering, failed_offset, first_error,
                has_key ? 1u : 0u, current ? 1u : 0u, mask,
                (maxwell3d->regs.reg_array[0x114c / 4] & 1U) ? 1u : 0u,
                instruction ? 1u : 0u, words[0] & 0xfffU,
                words[0], words[1], words[2], words[3]);
        }
    };
    // One bounded, engine-epoch-owned lowering cache, never a cross-title
    // static. The GMMU reader still checks ALL original bytes on every hit.
    auto native_translation_cache = native
        ? Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
              .AcquireGraphicsTranslationCache(maxwell3d, *native_ticket)
        : std::shared_ptr<Shader::Ampere::NativeTranslationCache>{};
    if (native && !native_translation_cache) {
        graphics_reject("no_cache", 0, 0, 0, 0, 0, 0, 0, false, false, 0,
                        nullptr);
        current_pipeline = nullptr;
        return nullptr;
    }
    bool stages_valid{};
    if (native) {
        // Before any GMMU shader reads, reject unsupported stage
        // combinations. In particular VertexA alone cannot generate a
        // Vulkan vertex module: it must be merged with VertexB.
        u32 configured_stages{};
        for (std::size_t i = 0; i < graphics_key.unique_hashes.size(); ++i) {
            if (maxwell3d->regs.IsShaderConfigEnabled(i) &&
                (i != 5 || maxwell3d->regs.rasterize_enable))
                configured_stages |= u32{1} << i;
        }
        const bool mesh_control = (maxwell3d->regs.reg_array[0x114c / 4] & 1U) != 0;
        const bool has_task = Shader::Ampere::NativeMeshTaskPresent(
            configured_stages, mesh_control);
        // A mesh Geometry slot is a header-only primitive output map.
        // Mesh shader capture hashes its complete GMMU bytes and is the
        // sole executable owner; the slot itself emits no SPIR-V module.
        if (!Shader::Ampere::NativeMeshGraphicsStageMaskSupported(
                configured_stages, mesh_control)) {
            graphics_reject("stage_mask", 0, 0, 0, 0, 0, 0, 0, false, true,
                            configured_stages, nullptr);
            current_pipeline = nullptr;
            return nullptr;
        }
        stages_valid = true;
        for (std::size_t i = 0; i < graphics_key.unique_hashes.size(); ++i) {
            if (!maxwell3d->regs.IsShaderConfigEnabled(i) ||
                (i == 5 && !maxwell3d->regs.rasterize_enable)) {
                graphics_key.unique_hashes[i] = 0;
                continue;
            }
            if (mesh_control && i == 4) {
                // Geometry is a primitive-output ProgramHeader for the
                // Mesh stage, and is included in the Mesh program's
                // diagnostic key. Never compile it independently.
                graphics_key.unique_hashes[i] = 0;
                continue;
            }
            // TessControl/TessEval must be paired by stage policy above;
            // Vulkan owns their linked RuntimeInfo and tessellation state.
            // Task/mesh are not represented by these graphics stage slots.
            if (i >= 6) {
                stages_valid = false;
                break;
            }
            const auto& program = maxwell3d->regs.pipelines[i];
            const auto address = Shader::Ampere::NativeGraphicsProgramAddress(
                program.reserved[0], program.reserved[1]);
            const auto stage = mesh_control && i == 1
                ? (has_task ? Shader::Stage::Task : Shader::Stage::Mesh)
                : mesh_control && i == 2 ? Shader::Stage::Mesh
                : i == 0 ? Shader::Stage::VertexA
                : Shader::StageFromIndex(i - 1);
            const u32 physical_bank = mesh_control &&
                (stage == Shader::Stage::Task || stage == Shader::Stage::Mesh)
                    ? Shader::Ampere::NativeMeshSlotCbufBank(stage, has_task)
                    : Shader::Ampere::NativeGraphicsCbufBank(stage);
            const VideoCommon::Ns2GraphicsCbufContext cbuf_context{
                gpu_memory, maxwell3d, physical_bank};
            const auto captured = VideoCommon::CaptureNs2GraphicsShaderFromGpu(
                *gpu_memory, address, static_cast<u32>(stage),
                native_translation_cache.get(), &cbuf_context);
            const bool capture_current =
                Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                    .IsGraphicsCurrent(maxwell3d, *native_ticket);
            if (!captured.Ready() || !captured.image.diagnostic_cache_key ||
                !capture_current) {
                const char* reason = !captured.Ready() ? "capture" :
                                     !captured.image.diagnostic_cache_key ? "key" :
                                     "epoch";
                graphics_reject(reason, static_cast<u32>(stage), address,
                                static_cast<u32>(captured.status),
                                static_cast<u32>(captured.image.status),
                                static_cast<u32>(captured.image.lowering_status),
                                captured.image.failed_native_offset,
                                captured.first_error_offset,
                                captured.image.diagnostic_cache_key != 0,
                                capture_current, configured_stages,
                                captured.failed_lowering_instruction
                                    ? &*captured.failed_lowering_instruction
                                    : nullptr);
                stages_valid = false;
                break;
            }
            graphics_key.unique_hashes[i] = captured.image.diagnostic_cache_key;
        }
    } else {
        stages_valid = RefreshStages(graphics_key.unique_hashes);
    }
    if (!stages_valid) {
#else
    if (!RefreshStages(graphics_key.unique_hashes)) {
#endif
        current_pipeline = nullptr;
        return nullptr;
    }
#ifdef PS5_NATIVE
    if (native_translation_cache) {
        LogNativeGraphicsTranslationCache(translation_logs,
                                          *native_translation_cache);
    }
#endif
    graphics_key.state.Refresh(*maxwell3d, dynamic_features);
    if (requested_samples != VK_SAMPLE_COUNT_1_BIT) {
        using Tegra::Texture::MsaaMode;
        MsaaMode mode{};
        switch (requested_samples) {
        case VK_SAMPLE_COUNT_2_BIT: mode = MsaaMode::Msaa2x1; break;
        case VK_SAMPLE_COUNT_4_BIT: mode = MsaaMode::Msaa2x2; break;
        case VK_SAMPLE_COUNT_8_BIT: mode = MsaaMode::Msaa4x2; break;
        case VK_SAMPLE_COUNT_16_BIT: mode = MsaaMode::Msaa4x4; break;
        default:
            current_pipeline = nullptr;
            return nullptr;
        }
        // Only the colour-only shadow variant exists. Ordinary guest MSAA,
        // MRTs and depth/stencil stay on the unmodified guest path.
        const auto& state = graphics_key.state;
        if (state.msaa_mode.Value() != MsaaMode::Msaa1x1 ||
            state.depth_enabled != 0 || state.color_formats[0] == 0 ||
            std::ranges::any_of(state.color_formats.begin() + 1,
                                state.color_formats.end(),
                                [](u8 fmt) { return fmt != 0; })) {
            current_pipeline = nullptr;
            return nullptr;
        }
        graphics_key.state.msaa_mode.Assign(mode);
        graphics_key.state.forced_color_resolve.Assign(1);
    }
    const bool static_vertex_input = graphics_key.state.dynamic_vertex_input != 0 &&
                                     ::Eden::DevVulkan::static_vertex_input &&
                                     EdenAttributeless({graphics_key.unique_hashes[0], graphics_key.unique_hashes[1]});
    if (static_vertex_input) {
        // Instance-rate streams as the registers set them (with every stream per vertex the
        // driver drew these wrong too); no attribute, so the key does not depend on what the
        // registers hold for attributes the shader does not read.
        const auto& regs = maxwell3d->regs;
        graphics_key.state.dynamic_vertex_input.Assign(0);
        graphics_key.state.enabled_divisors = 0;
        graphics_key.state.attributes = {};
        graphics_key.state.binding_divisors = {};
        for (size_t index = 0; index < Maxwell::NumVertexArrays; ++index) {
            const bool is_enabled = regs.vertex_stream_instances.IsInstancingEnabled(index);
            graphics_key.state.binding_divisors[index] =
                is_enabled ? regs.vertex_streams[index].frequency : 0;
            graphics_key.state.enabled_divisors |= (is_enabled ? u64{1} : 0) << index;
        }
        // The union's attribute_types now holds divisors: the next dynamic draw recomputes them
        // and sets its vertex input again (a static pipeline replaced it).
        maxwell3d->dirty.flags[Dirty::VertexInput] = true;
    }
    if (static_vertex_input && !eden_static_vertex_input_bound) {
        // Rebind the vertex buffers with their strides, dynamic state of the static pipeline.
        auto& flags = maxwell3d->dirty.flags;
        flags[VideoCommon::Dirty::VertexBuffers] = true;
        for (size_t index = 0; index < Maxwell::NumVertexArrays; ++index) {
            flags[VideoCommon::Dirty::VertexBuffer0 + index] = true;
        }
    }
    eden_static_vertex_input_bound = static_vertex_input;

#ifdef PS5_NATIVE
    // A GPU channel may unbind/rebind between the last mapped instruction
    // and the graphics cache lookup. Every native draw, including an LRU or
    // immediate Next(key) hit, must authenticate its original engine epoch.
    const auto native_session_current = [&]() {
        return !native || Service::Nvidia::Devices::NativeGpuChannelRegistry::
                   Instance().IsGraphicsCurrent(maxwell3d, *native_ticket);
    };
    if (!native_session_current()) {
        current_pipeline = nullptr;
        return nullptr;
    }
#endif
    if (current_pipeline) {
        GraphicsPipeline* const next{current_pipeline->Next(graphics_key)};
        if (next) {
            current_pipeline = next;
#ifdef PS5_NATIVE
            if (!native_session_current()) {
                current_pipeline = nullptr;
                return nullptr;
            }
            LogNativeGraphicsPipelineCache(next_logs, "next_hit");
#endif
            return BuiltPipeline(current_pipeline);
        }
    }
    GraphicsPipeline* selected = CurrentGraphicsPipelineSlowPath();
#ifdef PS5_NATIVE
    if (!native_session_current()) {
        current_pipeline = nullptr;
        return nullptr;
    }
#endif
    return selected;
}

#ifdef PS5_NATIVE
// Build a genuine VkComputePipeline from an authenticated Ampere shader's
// owned SPIR-V + Shader::Info. Never call ShaderCache::ComputeShader()
// (which parses Switch 1 Maxwell code) or serialize this in the NS1 cache.
// A caller must bind the matching QMD3 resource plan through ConfigureNative
// and perform its own channel-epoch check immediately before vkCmdDispatch.
// Use the device's actual SPIR-V profile/translation features for QMD3.
// The host synthetic test is not a substitute for device capability checks.
Shader::Ampere::NativeSpirvResult PipelineCache::CompileNativeComputeSpirv(
    Shader::Ampere::NativeMaxwellEnvironment& env,
    u32 qmd_enabled_cbuf_mask) const {
    auto native_host_info = host_info;
    native_host_info.support_byte_addressed_r16 =
        device.IsFormatSupported(VK_FORMAT_R16_SFLOAT,
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT,
            FormatType::Optimal) &&
        device.IsFormatSupported(VK_FORMAT_R32_UINT,
            VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT, FormatType::Optimal);
    return Shader::Ampere::CompileReviewedNativeComputeSpirv(
        env, native_host_info, profile, Shader::RuntimeInfo{},
        Shader::Backend::Bindings{}, qmd_enabled_cbuf_mask);
}

Shader::Ampere::NativeSpirvResult PipelineCache::CompileNativeComputeSpirvCached(
    Shader::Ampere::NativeMaxwellEnvironment& env,
    Shader::Ampere::NativeQmdComputeEnvironment& qmd_env,
    u32 qmd_enabled_cbuf_mask) {
    static std::atomic<u32> hit_logs{};
    static std::atomic<u32> miss_logs{};
    static std::atomic<u32> store_logs{};
    if (!native_compute_compile_cache) {
        try {
            native_compute_compile_cache =
                std::make_unique<NativeComputeCompileCache>();
        } catch (const std::bad_alloc&) {
            // Cache allocation must not reject a valid dispatch.
        }
        if (!native_compute_compile_cache) {
            LogNativeComputeCompileCache(miss_logs, "miss", "cache_alloc");
            return CompileNativeComputeSpirv(env, qmd_enabled_cbuf_mask);
        }
    }
    const auto settings = CaptureNativeComputeCompileSettings();
    if (!settings) {
        LogNativeComputeCompileCache(miss_logs, "miss", "settings");
        return CompileNativeComputeSpirv(env, qmd_enabled_cbuf_mask);
    }
    NativeComputeCacheLookup lookup{};
    if (const auto* cached = native_compute_compile_cache->Find(
            env, qmd_env, qmd_enabled_cbuf_mask, *settings, &lookup)) {
        try {
            auto result = *cached;
            LogNativeComputeCompileCache(hit_logs, "hit", "unchanged");
            return result;
        } catch (...) {
            // A copy failure must fall through to the normal compiler.
            LogNativeComputeCompileCache(miss_logs, "miss", "copy");
        }
    } else {
        LogNativeComputeCompileCache(miss_logs, "miss",
                                     NativeComputeLookupMissReason(lookup));
    }
    qmd_env.BeginCompileInputTrace();
    auto compiled = CompileNativeComputeSpirv(env, qmd_enabled_cbuf_mask);
    auto trace = qmd_env.EndCompileInputTrace();
    if (compiled.ComputeMetadataReady()) {
        try {
            const auto store = native_compute_compile_cache->Insert(
                env, qmd_enabled_cbuf_mask, *settings, std::move(trace), compiled);
            if (store != NativeComputeCacheStore::Stored) {
                LogNativeComputeCompileCache(
                    store_logs, "not_stored",
                    NativeComputeStoreFailureReason(store));
            }
        } catch (...) {
            // Cache allocation must not reject an already valid dispatch.
            LogNativeComputeCompileCache(store_logs, "not_stored", "exception");
        }
    }
    return compiled;
}

std::shared_ptr<ComputePipeline> PipelineCache::CreateNativeComputePipeline(
    const Shader::Ampere::NativeSpirvResult& shader, u64 shader_hash) {
    if (!shader_hash || !shader.ComputeMetadataReady() ||
        shader.words.size() < 6 || shader.words[0] != 0x07230203U ||
        device.HasBrokenCompute()) {
        return nullptr;
    }
    // Native QMD3 uses the shared reflected storage layout but bypasses
    // the legacy BufferCache slot limiter. Check the actual driver before
    // allocating a Vulkan descriptor layout or reusing a compiled pipeline.
    const auto storage_count = Shader::NumDescriptors(shader.info->storage_buffers_descriptors);
    if (storage_count > Shader::Info::MAX_SSBOS ||
        storage_count > device.GetMaxPerStageDescriptorStorageBuffers() ||
        storage_count > device.GetMaxDescriptorSetStorageBuffers())
        return nullptr;
    auto& registry = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
    const auto ticket = registry.CaptureComputeTicket(kepler_compute);
    if (!ticket) return nullptr;
    // A hash is only a lookup hint. Require the same live GPU process,
    // channel bind epoch AND entire SPIR-V payload before reusing a Vulkan
    // pipeline whose driver creation cost was already paid. The cache is
    // bounded by a memory budget, so a hit refreshes its LRU position.
    if (auto* const reused = native_compute_reuse.Find([&](const auto& entry) {
            return entry.process == ticket->process &&
                   entry.generation == ticket->generation &&
                   entry.channel_generation == ticket->channel_generation &&
                   entry.hash == shader_hash &&
                   entry.words.size() == shader.words.size() &&
                   std::equal(entry.words.begin(), entry.words.end(),
                              shader.words.begin()) &&
                   entry.pipeline && entry.pipeline->IsBound();
        })) {
        if (!registry.IsComputeCurrent(kepler_compute, *ticket)) return nullptr;
        return reused->pipeline;
    }
    try {
        vk::ShaderModule spv_module = BuildShader(device, shader.words);
        if (!spv_module ||
            !registry.IsComputeCurrent(kepler_compute, *ticket))
            return nullptr;
        // Synchronous construction, timeline-safe shared ownership.
        auto pipeline = std::make_shared<ComputePipeline>(
            device, scheduler, vulkan_pipeline_cache,
            descriptor_pool, guest_descriptor_queue, descriptor_buffer_ring,
            nullptr, nullptr, &shader_notify, *shader.info,
            std::move(spv_module), shader_hash);
        if (!registry.IsComputeCurrent(kepler_compute, *ticket) ||
            !pipeline->IsBound())
            return nullptr;
        // A successful cache bounded by a byte budget, never a negative
        // memo. Modules above the whole budget remain valid one-shot
        // dispatches instead of resident entries.
        if (native_compute_reuse.Fits(shader.words.size())) {
            try {
                NativeComputeReuse saved{
                    .process = ticket->process,
                    .generation = ticket->generation,
                    .channel_generation = ticket->channel_generation,
                    .hash = shader_hash,
                    .words = {shader.words.begin(), shader.words.end()},
                    .pipeline = pipeline,
                };
                native_compute_reuse.Insert(std::move(saved));
            } catch (const std::bad_alloc&) {
                // Cache allocation must not reject an already valid dispatch.
            }
        }
        return pipeline;
    } catch (const std::exception& exception) {
        LOG_WARNING(Render_Vulkan,
                    "Native QMD3 Compute pipeline creation rejected: {}",
                    exception.what());
        return nullptr;
    }
}
#endif

ComputePipeline* PipelineCache::CurrentComputePipeline() {
#ifdef PS5_NATIVE
    // An authenticated Ampere compute engine must never enter the legacy
    // Maxwell ShaderCache::ComputeShader() path: those 128-bit instructions
    // need the new QMD-scoped native SPIR-V pipeline and resource binding.
    // Until the renderer owns that real pipeline and submits the dispatch,
    // reject instead of compiling native bytes as Switch 1 Maxwell.
    if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
            .CaptureComputeTicket(kepler_compute))
        return nullptr;
#endif

    const ShaderInfo* const shader{ComputeShader()};
    if (!shader) {
        return nullptr;
    }
    const auto& qmd{kepler_compute->launch_description};
    const ComputePipelineCacheKey key{
        .unique_hash = shader->unique_hash,
        .shared_memory_size = qmd.shared_alloc,
        .workgroup_size{qmd.block_dim_x, qmd.block_dim_y, qmd.block_dim_z},
    };
#ifdef PS5_NATIVE
    // Alternating successful compute shaders need no unordered-map hash or
    // probe. Four fixed owner-local entries cover common dispatch sequences,
    // while failed keys and development first-use tracing retain the map path.
    if (!::Eden::DevVulkan::trace_pipelines) {
        // Most dispatches reuse the last key. Probe its slot first rather
        // than scanning four hints on each call after several shaders load.
        const auto& preferred = recent_compute_pipelines[preferred_compute_positive];
        if (preferred.pipeline && preferred.key == key) return preferred.pipeline;
        for (unsigned i = 0; i < recent_compute_pipelines.size(); ++i) {
            if (i == preferred_compute_positive) continue;
            const auto& recent = recent_compute_pipelines[i];
            // Positive slots fill contiguously before the four-entry ring
            // wraps. A cold lookup need not compare the unused tail.
            if (!recent.pipeline) break;
            if (recent.key == key) {
                // With only two active shaders, the newest preferred slot
                // handles one key and the other is always at most one probe
                // away. Avoid a cache-line write on every A/B dispatch.
                if (recent_compute_pipelines[2].pipeline)
                    preferred_compute_positive = i;
                return recent.pipeline;
            }
        }
    }
#endif
    const auto [pair, is_new]{compute_cache.try_emplace(key)};
    auto& pipeline{pair->second};
    if (is_new) {
#ifdef PS5_NATIVE
        // P0.1: time every cold compute CPU translation and driver enqueue.
        // The asynchronous Vulkan pipeline wait is reported separately.
        ::Eden::Performance::CachePhaseTimer first_use_compute_cost{
            ::Eden::Performance::CachePhase::ComputePipelineCreate,
            ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)};
#endif
#ifdef PS5_NATIVE
        ColdShaderMissTrace cold_miss{"compute", key.Hash(), false};
        GuestShaderRetryPolicy::BeginFirstUse();
#endif
        pipeline = CreateComputePipeline(key, shader);
#ifdef PS5_NATIVE
        first_use_compute_cost.Stop();
        cold_miss.Complete(static_cast<bool>(pipeline));
        if (!pipeline && GuestShaderRetryPolicy::MayRetry()) {
            // Bound recovery metadata without starving the latest failed
            // compute shaders after 32 earlier failed keys. This scan runs
            // ONLY on a new null pipeline, not per compute dispatch.
            if (failed_compute_retries.size() >= 32) {
                const auto oldest = std::min_element(
                    failed_compute_retries.begin(), failed_compute_retries.end(),
                    [](const auto& left, const auto& right) {
                        return left.second.eligible_at < right.second.eligible_at;
                    });
                if (oldest != failed_compute_retries.end()) {
                    failed_compute_retries.erase(oldest);
                }
            }
            failed_compute_retries.try_emplace(
                key, ComputeRetryState{
                    std::chrono::steady_clock::now() + std::chrono::seconds(2), false});
        }
#endif
    }
#ifdef PS5_NATIVE
    else if (!pipeline) {
        const auto failed = failed_compute_retries.find(key);
        if (failed != failed_compute_retries.end() && !failed->second.attempted &&
            std::chrono::steady_clock::now() >= failed->second.eligible_at) {
            // Mark before translation: persistent failure must never spin
            // within repeated compute dispatches.
            failed->second.attempted = true;
            ::Eden::Performance::CachePhaseTimer retry_compute_cost{
                ::Eden::Performance::CachePhase::ComputePipelineCreate,
                ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)};
            ColdShaderMissTrace cold_retry{"compute", key.Hash(), true};
            pipeline = CreateComputePipeline(key, shader);
            retry_compute_cost.Stop();
            cold_retry.Complete(static_cast<bool>(pipeline));
            // A consumed retry cannot repeat: the null compute_cache entry
            // is no longer marked retryable. Recycle its 32-key budget slot.
            failed_compute_retries.erase(failed);
        }
    }
#endif
    if (::Eden::DevVulkan::trace_pipelines && pipeline) {
        const auto first_use = ::Eden::PipelineTrace::compute_first_use.Record(
            ::Eden::DevVulkan::gpu_time_session.load(std::memory_order_acquire), pipeline.get());
        if (first_use != 0) {
            char text[160];
            std::snprintf(text, sizeof(text), "C%zu p=%p new=%d cs=%llx shared=%u wg=%u,%u,%u", first_use,
                          (const void*)pipeline.get(), int(is_new), (unsigned long long)key.unique_hash, unsigned(key.shared_memory_size),
                          unsigned(key.workgroup_size[0]), unsigned(key.workgroup_size[1]),
                          unsigned(key.workgroup_size[2]));
            ::Eden::Report("pipeline", text);
            LOG_INFO(Render_Vulkan, "EDEN_PIPELINE_FIRST_USE {}", text);
        }
    }
#ifdef PS5_NATIVE
    // Only successful pipelines enter the bounded owner-local memo.
    // A null shader still reaches the map's delayed one-shot retry on every
    // dispatch, without disturbing other valid compute pipeline keys.
    if (pipeline && !::Eden::DevVulkan::trace_pipelines) {
        auto& recent = recent_compute_pipelines[next_compute_positive];
        recent.key = key;
        recent.pipeline = pipeline.get();
        preferred_compute_positive = next_compute_positive;
        next_compute_positive = (next_compute_positive + 1) & 3u;
    }
#endif
    return pipeline.get();
}

void PipelineCache::LoadDiskResources(u64 title_id, std::stop_token stop_loading,
                                      const VideoCore::DiskResourceLoadCallback& callback) {
    if (title_id == 0) {
        return;
    }
    if (!pipeline_cache_filename.empty()) {
        serialization_thread.WaitForRequests();
        if (use_vulkan_pipeline_cache && !vulkan_pipeline_cache_filename.empty()) {
            SerializeVulkanPipelineCache(vulkan_pipeline_cache_filename, vulkan_pipeline_cache,
                                         CACHE_VERSION);
        }
    }

    const auto shader_dir{Common::FS::GetEdenPath(Common::FS::EdenPath::ShaderDir)};
    const auto base_dir{shader_dir / fmt::format("{:016x}", title_id)};
    if (!Common::FS::CreateDir(shader_dir) || !Common::FS::CreateDir(base_dir)) {
        LOG_ERROR(Common_Filesystem, "Failed to create pipeline cache directories");
        return;
    }
    pipeline_cache_filename = base_dir / "vulkan.bin";

    if (use_vulkan_pipeline_cache) {
        vulkan_pipeline_cache_filename = base_dir / "vulkan_pipelines.bin";
        vulkan_pipeline_cache =
            LoadVulkanPipelineCache(vulkan_pipeline_cache_filename, CACHE_VERSION);
    }

#ifdef PS5_NATIVE
    // ENCORE_PS5_CACHE_DIAG_BEGIN
    // Once per game load only: separate a missing per-title environment log,
    // a header-only log, and an existing cache whose records get rejected.
    // Never inspect or walk these files in the draw/submit hot path.
    struct DiskCacheProbe {
        bool present{};
        std::uintmax_t bytes{};
    };
    const auto probe_cache = [](const std::filesystem::path& path) -> DiskCacheProbe {
        std::error_code error;
        const auto bytes = std::filesystem::file_size(path, error);
        return {!error, error ? std::uintmax_t{} : bytes};
    };
    const auto env_before = probe_cache(pipeline_cache_filename);
    const auto driver_before = use_vulkan_pipeline_cache
                                   ? probe_cache(vulkan_pipeline_cache_filename)
                                   : DiskCacheProbe{};
    std::printf("EDEN_PS5_SHADER_CACHE_DISK title=%016llX stage=before"
                " env_present=%u env_bytes=%llu driver_enabled=%u"
                " driver_present=%u driver_bytes=%llu cache_version=%u\n",
                static_cast<unsigned long long>(title_id),
                unsigned(env_before.present),
                static_cast<unsigned long long>(env_before.bytes),
                unsigned(use_vulkan_pipeline_cache), unsigned(driver_before.present),
                static_cast<unsigned long long>(driver_before.bytes),
                unsigned(CACHE_VERSION));
    // ENCORE_PS5_CACHE_DIAG_END
    // The PS5 is launching one foreground game, so do not delay it by
    // compiling the full backlog of shaders from earlier sessions.
    // An already-stopped token is a special initialization-only request:
    // after naming the per-title cache, leave workers RUNNING for later jobs.
    if (stop_loading.stop_requested()) {
        LOG_INFO(Render_Vulkan, "PS5 lazy shader cache ready for {:016x}", title_id);
        return;
    }
#endif

#ifdef PS5_NATIVE
    // FC27: the old fixed 32-entry PREFIX admitted 18 compute and only
    // 14 graphics shaders from a 28.7 MiB cache. Thousands of newer records
    // were ignored and the GPU owner still translated 303 new graphics keys.
    // A recorded FC27 warm cache contains 710 valid pipeline records, yet the
    // 32-entry prewarm left 361 guest shaders to translate during the match.
    // FC27 PS5 25/11: 598 valid cached keys, only 128 restored in 704 ms,
    // and 243 first-use translations during gameplay. Prebuild the newest
    // 768 DISTINCT cached keys before guest Run when the existing file-size
    // limit allows it. Keep the 32-entry prefix for large/absent caches;
    // this changes no GPU barriers, shader output or draw ordering.
    constexpr size_t kStartupPrewarmPipelines = 32;
    constexpr size_t kRecentPrewarmPipelines = 768;
    constexpr std::uintmax_t kRecentShaderCacheScanLimit = 64ULL << 20;
    const bool prefer_recent_cache =
        env_before.present && env_before.bytes > 12 &&
        env_before.bytes <= kRecentShaderCacheScanLimit;
    const size_t prewarm_pipeline_limit =
        prefer_recent_cache ? kRecentPrewarmPipelines : kStartupPrewarmPipelines;
    using PrewarmKey = std::variant<ComputePipelineCacheKey, GraphicsPipelineCacheKey>;
    std::list<std::pair<PrewarmKey, Common::UniqueFunction<void>>> recent_cache_builds;
    const auto startup_prewarm_started = std::chrono::steady_clock::now();
    std::stop_source startup_reader;
#endif
    struct {
        std::mutex mutex;
        size_t total{};
        size_t built{};
        size_t valid{};
        bool has_loaded{};
#ifdef PS5_NATIVE
        std::exception_ptr worker_error;
#endif
        // ENCORE_PS5_CACHE_DIAG_BEGIN
#ifdef PS5_NATIVE
        // Updated only by the disk reader; the main thread reads after drain.
        size_t disk_compute_records{};
        size_t disk_graphics_records{};
        size_t disk_graphics_admitted{};
#endif
        // ENCORE_PS5_CACHE_DIAG_END
        std::unique_ptr<PipelineStatistics> statistics;
    } state;

    if (device.IsKhrPipelineExecutablePropertiesEnabled()) {
        state.statistics = std::make_unique<PipelineStatistics>(device);
    }
    const auto schedule_prewarm = [&]([[maybe_unused]] const auto& key,
                                      Common::UniqueFunction<void> build) {
#ifdef PS5_NATIVE
        // ThreadWorker does not catch task exceptions. Keep the first failure
        // until all accepted jobs have finished borrowing this loading state.
        build = Common::UniqueFunction<void>{[&state, task = std::move(build)]() mutable {
            try {
                task();
            } catch (...) {
                std::scoped_lock lock{state.mutex};
                if (!state.worker_error) state.worker_error = std::current_exception();
            }
        }};
        if (prefer_recent_cache) {
            // No driver work while scanning the file. Move-only jobs own all
            // shader environments and cannot outlive this loading function.
            // Discard oldest unstarted work without creating GPU pipelines.
            // Live misses append to the disk cache, including keys skipped by
            // earlier bounded prewarms. Retain the most recent occurrence of
            // each full typed key, not 128 possibly duplicate records.
            // The bounded list owns only unstarted jobs; no live GPU resource
            // or shader environment used by another worker is replaced.
            const PrewarmKey candidate{key};
            const auto duplicate = std::find_if(
                recent_cache_builds.begin(), recent_cache_builds.end(),
                [&](const auto& entry) { return entry.first == candidate; });
            if (duplicate != recent_cache_builds.end())
                recent_cache_builds.erase(duplicate);
            if (recent_cache_builds.size() == prewarm_pipeline_limit)
                recent_cache_builds.pop_front();
            recent_cache_builds.emplace_back(candidate, std::move(build));
            return;
        }
#endif
        workers.QueueWork(std::move(build));
        {
            std::scoped_lock lock{state.mutex};
            ++state.total;
        }
#ifdef PS5_NATIVE
        if (state.total == prewarm_pipeline_limit)
            startup_reader.request_stop();
#endif
    };
    const auto load_compute{[&](std::ifstream& file, FileEnvironment env) {
        // ENCORE_PS5_CACHE_DIAG_BEGIN
#ifdef PS5_NATIVE
        ++state.disk_compute_records;
#endif
        // ENCORE_PS5_CACHE_DIAG_END
        ComputePipelineCacheKey key;
        file.read(reinterpret_cast<char*>(&key), sizeof(key));

        schedule_prewarm(key, [this, key, env_ = std::move(env), &state, &callback]() mutable {
            ShaderPools pools;
            auto pipeline{CreateComputePipeline(pools, key, env_, state.statistics.get(), false)};
            std::scoped_lock lock{state.mutex};
            // Do not seed a failed Vulkan compute pipeline for future dispatches.
            if (pipeline && pipeline->IsBound()) {
                compute_cache.emplace(key, std::move(pipeline));
                ++state.valid;
            }
            ++state.built;
            if (state.has_loaded) {
                callback(VideoCore::LoadCallbackStage::Build, state.built, state.total);
            }
        });
    }};
    const auto load_graphics{[&](std::ifstream& file, std::vector<FileEnvironment> envs) {
        // ENCORE_PS5_CACHE_DIAG_BEGIN
#ifdef PS5_NATIVE
        ++state.disk_graphics_records;
#endif
        // ENCORE_PS5_CACHE_DIAG_END
        GraphicsPipelineCacheKey key;
        file.read(reinterpret_cast<char*>(&key), sizeof(key));

        // Disk records are untrusted: the six guest programs include both
        // VertexA and VertexB, even though Vulkan exposes five graphics stages.
        size_t env_index = 0;
        for (size_t index = 0; index < key.unique_hashes.size(); ++index) {
            if (key.unique_hashes[index] == 0) continue;
            if (env_index == envs.size() ||
                envs[env_index].ShaderStage() != (index == 0 ? Shader::Stage::VertexA
                                                            : Shader::StageFromIndex(index - 1))) {
                return;
            }
            ++env_index;
        }
        if (env_index == 0 || env_index != envs.size()) return;

        if ((key.state.extended_dynamic_state != 0) !=
                dynamic_features.has_extended_dynamic_state ||
            (key.state.extended_dynamic_state_2 != 0) !=
                dynamic_features.has_extended_dynamic_state_2 ||
            (key.state.extended_dynamic_state_2_logic_op != 0) !=
                dynamic_features.has_extended_dynamic_state_2_logic_op ||
            (key.state.extended_dynamic_state_3_blend != 0) !=
                dynamic_features.has_extended_dynamic_state_3_blend ||
            (key.state.extended_dynamic_state_3_enables != 0) !=
                dynamic_features.has_extended_dynamic_state_3_enables ||
            (key.state.color_write_enable_dynamic != 0) !=
                dynamic_features.has_color_write_enable ||
            ((key.state.dynamic_vertex_input != 0) !=
                 dynamic_features.has_dynamic_vertex_input &&
             !(dynamic_features.has_dynamic_vertex_input &&
               ::Eden::DevVulkan::static_vertex_input &&
               EdenAttributelessStaticKey(key.state)))) {
            return;
        }

        const bool key_requests_provoking_last = key.state.provoking_vertex_last != 0;
        if (key_requests_provoking_last && !dynamic_features.has_provoking_vertex_last_mode) {
            return;
        }

        const bool key_uses_transform_feedback = key.state.xfb_enabled != 0;
        if (key_uses_transform_feedback && key_requests_provoking_last &&
            !dynamic_features.has_provoking_vertex_tf_preserve) {
            return;
        }

        schedule_prewarm(key, [this, key, envs_ = std::move(envs), &state, &callback]() mutable {
            ShaderPools pools;
            boost::container::static_vector<Shader::Environment*, Maxwell::MaxShaderProgram> env_ptrs;
            for (auto& env : envs_) {
                env_ptrs.push_back(&env);
            }
            auto pipeline{CreateGraphicsPipeline(pools, key, MakeSpan(env_ptrs),
                                                 state.statistics.get(), false)};

            std::scoped_lock lock{state.mutex};
            // Leave a failed Vulkan build absent from the prewarm map,
            // so the normal first-use path may try the key again.
#ifdef PS5_NATIVE
            if (pipeline && pipeline->CanExecuteDraw()) {
#else
            if (pipeline) {
#endif
                graphics_cache.emplace(key, std::move(pipeline));
                ++state.valid;
            }
            ++state.built;
            if (state.has_loaded) {
                callback(VideoCore::LoadCallbackStage::Build, state.built, state.total);
            }
        });
        // ENCORE_PS5_CACHE_DIAG_BEGIN
#ifdef PS5_NATIVE
        ++state.disk_graphics_admitted;
#endif
        // ENCORE_PS5_CACHE_DIAG_END
    }};
    // Only the reader observes the quota stop. Passing this token to
    // workers.WaitForRequests() would permanently request_stop() on the
    // shader-builder pool, breaking first-use shaders later in gameplay.
#ifdef PS5_NATIVE
    // Newest-entry mode must read to the last VALID record (also repairing
    // a corrupt tail); large caches retain the old first-32 stop token.
    const std::stop_token reader_token{
        prefer_recent_cache ? stop_loading : startup_reader.get_token()};
#else
    const std::stop_token reader_token{stop_loading};
#endif
#ifdef PS5_NATIVE
    // The progress callback below also runs before the normal drain and can
    // throw. Keep locally borrowed prewarm state alive on EVERY exceptional
    // exit, not only failures of the disk reader. No extra wait on success.
    struct PrewarmDrain {
        Common::ThreadWorker& compiler;
        bool joined{};
        ~PrewarmDrain() {
            if (!joined) compiler.WaitForRequests();
        }
    } prewarm_drain{workers};
#endif
#ifdef PS5_NATIVE
    // A damaged disk cache or an enqueue failure can interrupt the reader
    // after jobs borrowed local state. Always reach the non-cancelling drain.
    try {
#endif
        VideoCommon::LoadPipelines(reader_token, pipeline_cache_filename, CACHE_VERSION, load_compute,
                                   load_graphics);
#ifdef PS5_NATIVE
        if (prefer_recent_cache && !stop_loading.stop_requested()) {
            for (auto& entry : recent_cache_builds) {
                workers.QueueWork(std::move(entry.second));
                std::scoped_lock lock{state.mutex};
                ++state.total;
            }
            recent_cache_builds.clear();
        }
    } catch (const std::exception& error) {
        LOG_WARNING(Render_Vulkan, "PS5 shader prewarm aborted: {}", error.what());
    } catch (...) {
        LOG_WARNING(Render_Vulkan, "PS5 shader prewarm aborted: unknown exception");
    }
#endif

    LOG_INFO(Render_Vulkan, "Total Pipeline Count: {}", state.total);

    std::unique_lock lock{state.mutex};
    callback(VideoCore::LoadCallbackStage::Build, 0, state.total);
    state.has_loaded = true;
    lock.unlock();

#ifdef PS5_NATIVE
    // A cancelled title-cache load must never stop the persistent shader
    // compiler pool: StatefulThreadWorker::WaitForRequests(stop_token)
    // requests stop on every worker when that token is cancelled.
    // Only the disk reader observes cancellation. The bounded queued jobs
    // must complete before their borrowed stack state can be destroyed.
    workers.WaitForRequests();
    prewarm_drain.joined = true;
    // Propagate the original failure on the loading owner, not std::terminate
    // on a worker. Never advertise a partial failed cache as a successful load.
    if (state.worker_error) std::rethrow_exception(state.worker_error);
#else
    workers.WaitForRequests(stop_loading);
#endif
#ifdef PS5_NATIVE
    // Completed attempts include failed native handles; track valid results.
    // One startup summary, never a per-frame or per-draw instrumentation cost.
    const auto startup_prewarm_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - startup_prewarm_started).count();
    std::printf("EDEN_PS5_SHADER_PREWARM queued=%zu completed=%zu valid=%zu rejected=%zu prebuild_ms=%lld limit=%zu\n",
                state.total, state.built, state.valid, state.built - state.valid,
                static_cast<long long>(startup_prewarm_ms), prewarm_pipeline_limit);
    // ENCORE_PS5_CACHE_DIAG_BEGIN
    const auto env_after = probe_cache(pipeline_cache_filename);
    std::printf("EDEN_PS5_SHADER_CACHE_ADMISSION title=%016llX"
                " env_before_present=%u env_before_bytes=%llu"
                " env_after_present=%u env_after_bytes=%llu"
                " compute_records=%zu graphics_records=%zu graphics_filtered=%zu"
                " queued=%zu cache_version=%u\n",
                static_cast<unsigned long long>(title_id),
                unsigned(env_before.present),
                static_cast<unsigned long long>(env_before.bytes),
                unsigned(env_after.present),
                static_cast<unsigned long long>(env_after.bytes),
                state.disk_compute_records, state.disk_graphics_records,
                state.disk_graphics_records - state.disk_graphics_admitted,
                state.total, unsigned(CACHE_VERSION));
    // ENCORE_PS5_CACHE_DIAG_END
#endif

    if (use_vulkan_pipeline_cache) {
        SerializeVulkanPipelineCache(vulkan_pipeline_cache_filename, vulkan_pipeline_cache,
                                     CACHE_VERSION);
#ifndef PS5_NATIVE
        size_t size = 0;
        vulkan_pipeline_cache.Read(&size, nullptr);
        last_cache_size.store(size, std::memory_order_relaxed);
#endif
        last_flush = std::chrono::steady_clock::now();
    }

    if (state.statistics) {
        state.statistics->Report();
    }
}

void PipelineCache::QueueVulkanPipelineCacheFlush() {
    if (!use_vulkan_pipeline_cache || vulkan_pipeline_cache_filename.empty()) {
        return;
    }
#ifdef PS5_NATIVE
    // Recover a failed background serialization without racing the owner's
    // non-atomic quota. The existing time gate still bounds retry frequency.
    if (flush_worker_failed.exchange(false, std::memory_order_acq_rel)) {
        pipelines_since_flush = VULKAN_CACHE_FLUSH_PIPELINES;
    }
#endif
    if (++pipelines_since_flush < VULKAN_CACHE_FLUSH_PIPELINES) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto megabytes = last_cache_size.load(std::memory_order_relaxed) / (1024 * 1024);
    const std::chrono::seconds interval{
        std::max<size_t>(VULKAN_CACHE_FLUSH_MIN_SECONDS, megabytes)};
    if (last_flush.time_since_epoch().count() != 0 && now - last_flush < interval) {
        return;
    }
    if (flush_in_flight.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    pipelines_since_flush = 0;
    last_flush = now;
    // A transient driver-cache read or serializer exception must not pin
    // flush_in_flight=true for the lifetime of the foreground title.
    // Keep the existing periodic budget, filename and background worker.
    try {
        serialization_thread.QueueWork([this] {
            struct ReleaseFlush {
                std::atomic_bool& in_flight;
                ~ReleaseFlush() { in_flight.store(false, std::memory_order_release); }
            } release{flush_in_flight};
#ifdef PS5_NATIVE
            // RADV serializes cache objects under the same internal lock used
            // by compilation lookups/inserts. Do not start an optional full
            // snapshot while mandatory first-use work is already pending.
            // Re-arm the existing quota/cooldown; never sleep on this worker,
            // which also owns mandatory shader environment persistence.
            // This is an admission check, not mutual exclusion with a build
            // that starts after the check.
            if (pending_first_use_graphics_builds.load(std::memory_order_acquire) != 0 ||
                pending_first_use_compute_builds.load(std::memory_order_acquire) != 0) {
                flush_worker_failed.store(true, std::memory_order_release);
                return;
            }
#endif
            try {
                SerializeVulkanPipelineCache(vulkan_pipeline_cache_filename, vulkan_pipeline_cache,
                                             CACHE_VERSION);
#ifndef PS5_NATIVE
                size_t size = 0;
                vulkan_pipeline_cache.Read(&size, nullptr);
                last_cache_size.store(size, std::memory_order_relaxed);
#endif
            } catch (const std::exception& error) {
#ifdef PS5_NATIVE
                // Signal a new checkpoint, but only the GPU owner may update
                // the ordinary pipeline build quota on its next call.
                flush_worker_failed.store(true, std::memory_order_release);
#endif
                LOG_WARNING(Render_Vulkan, "Deferred driver cache flush failed: {}", error.what());
            } catch (...) {
#ifdef PS5_NATIVE
                flush_worker_failed.store(true, std::memory_order_release);
#endif
                LOG_WARNING(Render_Vulkan, "Deferred driver cache flush failed: unknown exception");
            }
        });
    } catch (const std::exception& error) {
        flush_in_flight.store(false, std::memory_order_release);
        // Keep this checkpoint due for a later retry, without bypassing the
        // existing time gate if the serializer is temporarily unavailable.
        pipelines_since_flush = VULKAN_CACHE_FLUSH_PIPELINES;
        LOG_WARNING(Render_Vulkan, "Deferred cache flush queue rejected: {}", error.what());
    } catch (...) {
        flush_in_flight.store(false, std::memory_order_release);
        pipelines_since_flush = VULKAN_CACHE_FLUSH_PIPELINES;
        LOG_WARNING(Render_Vulkan, "Deferred cache flush queue rejected: unknown exception");
    }
}

GraphicsPipeline* PipelineCache::CurrentGraphicsPipelineSlowPath() {
#ifdef PS5_NATIVE
    static std::atomic<u32> cache_hit_logs{};
    static std::atomic<u32> build_logs{};
    static std::atomic<u32> retry_logs{};
#endif
    const auto [pair, is_new]{graphics_cache.try_emplace(graphics_key)};
    auto& pipeline{pair->second};
    if (is_new) {
#ifdef PS5_NATIVE
        // F07: first-use guest shader translation and SPIR-V generation are
        // synchronous even when the Vulkan pipeline build is queued.
        // Count EVERY cold miss with Detailed Logging, not one in 16 draws.
        // Quiet releases take no clock readings on this path.
        ::Eden::Performance::CachePhaseTimer first_use_cpu_phase{
            ::Eden::Performance::CachePhase::GraphicsPipelineCreate,
            ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)};
#endif
#ifdef PS5_NATIVE
        ColdShaderMissTrace cold_miss{"graphics", graphics_key.Hash(), false};
        GuestShaderRetryPolicy::BeginFirstUse();
        LogNativeGraphicsPipelineCache(build_logs, "build");
#endif
        pipeline = CreateGraphicsPipeline();
#ifdef PS5_NATIVE
        first_use_cpu_phase.Stop();
        cold_miss.Complete(static_cast<bool>(pipeline));
        if (!pipeline && GuestShaderRetryPolicy::MayRetry()) {
            // Failed-key retry metadata is capped, but a burst of >=64
            // failures must not permanently deny NEW shaders their one
            // delayed recovery attempt. Rotate only on failure, never on a
            // successful draw or during the hot null-cache lookup.
            if (failed_graphics_retries.size() >= 64) {
                const auto oldest = std::min_element(
                    failed_graphics_retries.begin(), failed_graphics_retries.end(),
                    [](const auto& left, const auto& right) {
                        return left.second.eligible_at < right.second.eligible_at;
                    });
                if (oldest != failed_graphics_retries.end()) {
                    failed_graphics_retries.erase(oldest);
                }
            }
            failed_graphics_retries.try_emplace(
                graphics_key, GraphicsRetryState{
                    std::chrono::steady_clock::now() + std::chrono::seconds(2), false});
        }
#endif
    }
#ifdef PS5_NATIVE
    else if (!pipeline) {
        const auto failed = failed_graphics_retries.find(graphics_key);
        if (failed != failed_graphics_retries.end() && !failed->second.attempted &&
            std::chrono::steady_clock::now() >= failed->second.eligible_at) {
            // Publish the attempted bit BEFORE the potentially expensive
            // guest IR/SPIR-V translation. Repeated failed HUD draws stay O(1).
            failed->second.attempted = true;
            LogNativeGraphicsPipelineCache(retry_logs, "retry");
            ::Eden::Performance::CachePhaseTimer retry_cpu_cost{
                ::Eden::Performance::CachePhase::GraphicsPipelineCreate,
                ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)};
            ColdShaderMissTrace cold_retry{"graphics", graphics_key.Hash(), true};
            pipeline = CreateGraphicsPipeline();
            retry_cpu_cost.Stop();
            cold_retry.Complete(static_cast<bool>(pipeline));
            // The null graphics_cache entry itself guarantees at most one
            // retry for this key. Retaining consumed retry metadata would
            // exhaust the 64-key budget after unrelated transient failures.
            failed_graphics_retries.erase(failed);
        }
    } else {
        LogNativeGraphicsPipelineCache(cache_hit_logs, "cache_hit");
    }
#endif
    if (!pipeline) {
        return nullptr;
    }
    if (current_pipeline) {
        current_pipeline->AddTransition(pipeline.get());
    }
    current_pipeline = pipeline.get();
    if (::Eden::DevVulkan::trace_pipelines) {
        const auto first_use = ::Eden::PipelineTrace::graphics_first_use.Record(
            ::Eden::DevVulkan::gpu_time_session.load(std::memory_order_acquire), current_pipeline);
        if (first_use != 0) {
            const auto& h = graphics_key.unique_hashes;
            char text[256];
            std::snprintf(text, sizeof(text), "G%zu p=%p new=%d va=%llx vb=%llx tc=%llx te=%llx gs=%llx fs=%llx",
                          first_use, (const void*)current_pipeline, int(is_new), (unsigned long long)h[0], (unsigned long long)h[1],
                          (unsigned long long)h[2], (unsigned long long)h[3], (unsigned long long)h[4],
                          (unsigned long long)h[5]);
            ::Eden::Report("pipeline", text);
            LOG_INFO(Render_Vulkan, "EDEN_PIPELINE_FIRST_USE {}", text);
        }
    }
    return BuiltPipeline(current_pipeline);
}

GraphicsPipeline* PipelineCache::BuiltPipeline(GraphicsPipeline* pipeline) const noexcept {
    if (pipeline->IsBuilt()) {
        return pipeline;
    }
#ifdef PS5_NATIVE
    // Prefer correct output over a missing shader draw. A not-yet-built
    // async pipeline is safe to return: ConfigureDraw records an ordered
    // scheduler-worker wait, and R378's SCOPE_EXIT publishes completion
    // even on worker failure. No waiting under the guest cache pair here.
    // The standard "skip complex first-use draws" policy stays unchanged
    // on desktop/mobile, where it can improve cold first-use frame times.
    return pipeline;
#endif
    if (!use_asynchronous_shaders) {
        return pipeline;
    }
    // If games are using a small index count, we can assume these are full screen quads.
    // Usually these shaders are only used once for building textures so we can assume they
    // can't be built async
    const auto& draw_state = maxwell3d->draw_manager.draw_state;
    if (draw_state.index_buffer.count <= 6 || draw_state.vertex_buffer.count <= 6) {
        return pipeline;
    }
    return nullptr;
}

#ifdef PS5_NATIVE
// This is the existing detailed GPU failure's missing replay artifact, not a
// new shader fallback. Copy only reads already performed by the translator;
// never fetch another guest CBUF or publish anything into the normal cache.
template <typename Environments>
bool SaveFailedNs1ShaderEnvironmentReplay(const GraphicsPipelineCacheKey& key,
                                          const Environments& environments,
                                          const std::filesystem::path& shader_cache_file,
                                          unsigned rejected_before, unsigned rejected_after,
                                          u32 cache_version) noexcept {
    if (shader_cache_file.empty() || rejected_after <= rejected_before ||
        rejected_after > 16) return false;
    std::filesystem::path staging;
    bool saved{};
    try {
        boost::container::static_vector<const GenericEnvironment*, Maxwell::MaxShaderProgram>
            env_ptrs;
        for (size_t index = 0; index < Maxwell::MaxShaderProgram; ++index) {
            if (key.unique_hashes[index] != 0)
                env_ptrs.push_back(&environments.envs[index]);
        }
        // No autonomous replay is possible if the shader read code outside
        // its cached snapshot. Leave the failure unchanged and decline export.
        if (env_ptrs.empty() ||
            !std::ranges::all_of(env_ptrs, &GenericEnvironment::CanBeSerialized))
            return false;
        const auto output = shader_cache_file.parent_path() /
            fmt::format("ns1_failed_shader_{:016x}.bin", key.Hash());
        std::error_code error;
        if (std::filesystem::exists(output, error) || error)
            return false;
        staging = output;
        staging += ".tmp";
        std::filesystem::remove(staging, error);
        if (!error) {
            // Existing environment cache format; separate file per failed key.
            SerializePipeline(key, env_ptrs, staging, cache_version);
            const auto bytes = std::filesystem::file_size(staging, error);
            constexpr std::uintmax_t MaxReplayBytes = std::uintmax_t{16} << 20;
            if (!error && bytes > sizeof(key) + 32 && bytes <= MaxReplayBytes) {
                std::filesystem::rename(staging, output, error);
                saved = !error;
            }
        }
    } catch (...) {
        // Diagnostic failures must not replace the original shader failure.
    }
    if (!saved && !staging.empty()) {
        std::error_code cleanup_error;
        std::filesystem::remove(staging, cleanup_error);
    }
    return saved;
}
#endif

std::unique_ptr<GraphicsPipeline> PipelineCache::CreateGraphicsPipeline(
    ShaderPools& pools, const GraphicsPipelineCacheKey& key,
    std::span<Shader::Environment* const> envs, PipelineStatistics* statistics,
    bool build_in_parallel, bool parallel_translate_stages) try {
#ifdef PS5_NATIVE
    // The optional optimizer must yield to foreground graphics translation
    // even before the first-use Vulkan pipeline reaches the worker queue.
    // Disk prewarm passes build_in_parallel=false and remains uncounted.
    GraphicsTranslationPriorityScope translation_priority{build_in_parallel};
#endif
    auto hash = key.Hash();
    LOG_DEBUG(Render_Vulkan, "{:#016x}", hash);
    size_t env_index{0};
    std::array<Shader::IR::Program, Maxwell::MaxShaderProgram> programs;
#ifdef PS5_NATIVE
    // Eden #4503 drops known-broken non-NVIDIA fragment shaders entirely.
    // On PS5 that visibly removes guest draws. Keep the exact predicate but
    // route only matching programs through the newer Lichii/Eglantine
    // broadcast/select SPIR-V fallback.
    std::array<bool, Maxwell::MaxShaderProgram> fragment_shuffle_fallback{};
#endif
    const bool uses_vertex_a{key.unique_hashes[0] != 0};
    const bool uses_vertex_b{key.unique_hashes[1] != 0};

    // Layer passthrough generation for devices without VK_EXT_shader_viewport_index_layer
    Shader::IR::Program* layer_source_program{};

#ifdef PS5_NATIVE
    // Lichii's stage-parallel model adapted to Encore's active renderer:
    // every stage owns its IR pools until SPIR-V emission has consumed the
    // resulting Program. Only NS1 first-use calls can enable this flag; NS2
    // native keeps its authenticated GMMU/channel translation synchronous.
    std::array<std::unique_ptr<ShaderPools>, Maxwell::MaxShaderProgram> parallel_pools{};
    std::array<std::unique_ptr<Shader::IR::Program>, Maxwell::MaxShaderProgram>
        parallel_programs{};
    std::array<std::exception_ptr, Maxwell::MaxShaderProgram> parallel_errors{};
    // CachePhaseTimer's per-key shader attribution is intentionally thread-local.
    // Give every stage worker a private accumulator, then merge after the owner
    // joins them so EDEN_VULKAN_SHADER_MISS keeps the pre-parallel accounting.
    std::array<::Eden::Performance::ShaderMissStageCosts, Maxwell::MaxShaderProgram>
        parallel_stage_costs{};

    // Worker translation must never traverse the live guest GMMU. Snapshot
    // every guest byte that CFG/IR may consult while still on the GPU owner:
    // shader code is already copied by GetGraphicsEnvironments/SetCachedSize,
    // and this block captures the TIC pool plus enabled per-stage CBUFs.
    constexpr u32 DisabledSnapshotCbuf = (std::numeric_limits<u32>::max)();
    constexpr u64 MaxTextureSnapshotBytes = u64{4} << 20;
    constexpr u64 MaxCbufSnapshotBytes =
        u64{Maxwell::MaxShaderStage} * Maxwell::MaxConstBuffers *
        Maxwell::MaxConstBufferSize;
    constexpr u64 MaxShaderSnapshotBytes =
        MaxTextureSnapshotBytes + MaxCbufSnapshotBytes;
    std::vector<u8> parallel_texture_snapshot;
    std::array<std::array<std::vector<u8>, Maxwell::MaxConstBuffers>,
               Maxwell::MaxShaderStage>
        parallel_cbuf_storage{};
    std::array<std::array<const u8*, Maxwell::MaxConstBuffers>,
               Maxwell::MaxShaderStage>
        parallel_cbuf_ptrs{};
    std::array<std::array<u32, Maxwell::MaxConstBuffers>,
               Maxwell::MaxShaderStage>
        parallel_cbuf_sizes{};
    for (auto& sizes : parallel_cbuf_sizes) {
        sizes.fill(DisabledSnapshotCbuf);
    }

    GPUVAddr snapshot_texture_base{};
    u32 snapshot_texture_limit{};
    bool snapshot_via_header_index{};
    u32 snapshot_viewport_transform_state{};

    if (parallel_translate_stages) {
        for (Shader::Environment* const env : envs) {
            // HLE replacement lookup still belongs to Maxwell3D::replace_table.
            // Keep those rare shaders on the GPU owner until that table has an
            // immutable per-environment representation too.
            if (env->HasHLEMacroState()) {
                parallel_translate_stages = false;
                break;
            }
        }
    }

    if (parallel_translate_stages) {
        // Disk prewarm uses FileEnvironment and can run without a bound
        // graphics channel. Only the live NS1 owner may read these registers.
        const auto& snapshot_tex_header = maxwell3d->regs.tex_header;
        snapshot_texture_base = snapshot_tex_header.Address();
        snapshot_texture_limit = static_cast<u32>(snapshot_tex_header.limit);
        snapshot_via_header_index =
            maxwell3d->regs.sampler_binding == Maxwell::SamplerBinding::ViaHeaderBinding;
        snapshot_viewport_transform_state =
            maxwell3d->regs.viewport_scale_offset_enabled;
        const u64 snapshot_texture_bytes =
            (u64{snapshot_texture_limit} + 1) * sizeof(Tegra::Texture::TICEntry);
        bool snapshot_ok =
            snapshot_texture_bytes <= MaxTextureSnapshotBytes &&
            snapshot_texture_base <=
                (std::numeric_limits<GPUVAddr>::max)() - (snapshot_texture_bytes - 1) &&
            gpu_memory->IsWithinGPUAddressRange(
                snapshot_texture_base + snapshot_texture_bytes - 1);
        u64 snapshot_bytes = snapshot_texture_bytes;
        std::array<bool, Maxwell::MaxShaderStage> stage_needed{};
        for (size_t index = 0; index < Maxwell::MaxShaderProgram; ++index) {
            if (key.unique_hashes[index] == 0) {
                continue;
            }
            const size_t physical_stage = index <= 1 ? 0 : index - 1;
            stage_needed[physical_stage] = true;
        }

        for (size_t stage = 0; snapshot_ok && stage < Maxwell::MaxShaderStage; ++stage) {
            if (!stage_needed[stage]) {
                continue;
            }
            const auto& cbufs = maxwell3d->state.shader_stages[stage].const_buffers;
            for (size_t bank = 0; bank < Maxwell::MaxConstBuffers; ++bank) {
                const auto& cbuf = cbufs[bank];
                if (!cbuf.enabled) {
                    continue;
                }
                if (cbuf.size > Maxwell::MaxConstBufferSize ||
                    snapshot_bytes > MaxShaderSnapshotBytes - cbuf.size) {
                    snapshot_ok = false;
                    break;
                }
                parallel_cbuf_sizes[stage][bank] = cbuf.size;
                snapshot_bytes += cbuf.size;
                if (cbuf.size == 0) {
                    continue;
                }
                const u64 last_offset = u64{cbuf.size} - 1;
                if (cbuf.address >
                        (std::numeric_limits<GPUVAddr>::max)() - last_offset ||
                    !gpu_memory->IsFullyMappedRange(cbuf.address, cbuf.size)) {
                    snapshot_ok = false;
                    break;
                }
            }
        }

        if (snapshot_ok) {
            try {
                parallel_texture_snapshot.resize(
                    static_cast<size_t>(snapshot_texture_bytes));
                // Normal owner-thread reads preserve GPU-written descriptor/
                // uniform bytes before workers are allowed to consume them.
                gpu_memory->ReadBlock(snapshot_texture_base,
                                      parallel_texture_snapshot.data(),
                                      parallel_texture_snapshot.size());
                for (size_t stage = 0; stage < Maxwell::MaxShaderStage; ++stage) {
                    if (!stage_needed[stage]) {
                        continue;
                    }
                    const auto& cbufs =
                        maxwell3d->state.shader_stages[stage].const_buffers;
                    for (size_t bank = 0; bank < Maxwell::MaxConstBuffers; ++bank) {
                        const u32 bytes = parallel_cbuf_sizes[stage][bank];
                        if (bytes == DisabledSnapshotCbuf || bytes == 0) {
                            continue;
                        }
                        auto& storage = parallel_cbuf_storage[stage][bank];
                        storage.resize(bytes);
                        gpu_memory->ReadBlock(cbufs[bank].address, storage.data(),
                                              storage.size());
                        parallel_cbuf_ptrs[stage][bank] = storage.data();
                    }
                }
            } catch (const std::bad_alloc&) {
                snapshot_ok = false;
            }
        }
        parallel_translate_stages = snapshot_ok;
    }

    if (parallel_translate_stages) try {
        // QueueWork and pool allocation may throw after earlier tasks borrowed
        // these locals. Drain before unwinding, without stopping persistent workers.
        struct TranslationDrain {
            Common::ThreadWorker& worker;
            bool joined{};
            ~TranslationDrain() {
                if (!joined) worker.WaitForRequests();
            }
        } translation_drain{shader_translation_workers};
        // The GPU owner would otherwise sit idle until every stage completes.
        // Queue the preceding stages, then translate the final active stage
        // locally using exactly the same immutable snapshot and private pools.
        size_t parallel_env_index{};
        const size_t parallel_stage_count = envs.size();
        for (size_t index = 0; index < Maxwell::MaxShaderProgram; ++index) {
            if (key.unique_hashes[index] == 0) {
                continue;
            }
            Shader::Environment* const env = envs[parallel_env_index++];
            const u32 cfg_offset{
                static_cast<u32>(env->StartAddress() + sizeof(Shader::ProgramHeader))};
            parallel_pools[index] = std::make_unique<ShaderPools>();
            ShaderPools* const stage_pools = parallel_pools[index].get();
            const bool exits_to_dispatcher = index == 0;
            const size_t physical_stage = index <= 1 ? 0 : index - 1;
            auto translate_stage =
                [this, env, stage_pools, cfg_offset, exits_to_dispatcher, index,
                 physical_stage, snapshot_texture_base, snapshot_texture_limit,
                 snapshot_via_header_index, snapshot_viewport_transform_state,
                 &parallel_texture_snapshot, &parallel_cbuf_ptrs,
                 &parallel_cbuf_sizes, &parallel_programs, &parallel_errors,
                 &parallel_stage_costs] {
                    struct ShaderMissStageScope {
                        ::Eden::Performance::ShaderMissStageCosts* previous{
                            ::Eden::Performance::shader_miss_stage_active};
                        explicit ShaderMissStageScope(
                            ::Eden::Performance::ShaderMissStageCosts* current) noexcept {
                            ::Eden::Performance::shader_miss_stage_active = current;
                        }
                        ~ShaderMissStageScope() {
                            ::Eden::Performance::shader_miss_stage_active = previous;
                        }
                    } shader_miss_stage_scope{&parallel_stage_costs[index]};
                    struct ImmutableGuestSnapshotScope {
                        ImmutableGuestSnapshotScope(
                            GPUVAddr texture_base, u32 texture_limit,
                            const std::vector<u8>& texture, bool via_header_index,
                            u32 viewport_transform_state,
                            const std::array<const u8*, Maxwell::MaxConstBuffers>& cbuf_data,
                            const std::array<u32, Maxwell::MaxConstBuffers>& cbuf_sizes) {
                            VideoCommon::SetShaderTranslationSnapshotForThread(
                                texture_base, texture_limit, texture.data(),
                                via_header_index, viewport_transform_state,
                                cbuf_data.data(), cbuf_sizes.data(),
                                Maxwell::MaxConstBuffers);
                        }
                        ~ImmutableGuestSnapshotScope() {
                            VideoCommon::ClearShaderTranslationSnapshotForThread();
                        }
                    } immutable_snapshot_scope{
                        snapshot_texture_base, snapshot_texture_limit,
                        parallel_texture_snapshot, snapshot_via_header_index,
                        snapshot_viewport_transform_state,
                        parallel_cbuf_ptrs[physical_stage],
                        parallel_cbuf_sizes[physical_stage]};
                    try {
                        ::Eden::Performance::CachePhaseTimer cfg_stage_cost{
                            ::Eden::Performance::CachePhase::ShaderCfg,
                            ::Eden::Performance::detailed_gpu_profile.load(
                                std::memory_order_relaxed)};
                        auto cfg_cost = Eden::Performance::VulkanTimer(20);
                        Shader::Maxwell::Flow::CFG cfg(
                            *env, stage_pools->flow_block, cfg_offset, exits_to_dispatcher);
                        cfg_cost.reset();
                        cfg_stage_cost.Stop();
                        auto program = ([&] {
                            auto cost = Eden::Performance::VulkanTimer(21);
                            ::Eden::Performance::CachePhaseTimer stage_cost{
                                ::Eden::Performance::CachePhase::ShaderIr,
                                ::Eden::Performance::detailed_gpu_profile.load(
                                    std::memory_order_relaxed)};
                            return TranslateProgram(stage_pools->inst, stage_pools->block,
                                                    *env, cfg, host_info);
                        }());
                        parallel_programs[index] =
                            std::make_unique<Shader::IR::Program>(std::move(program));
                    } catch (...) {
                        parallel_errors[index] = std::current_exception();
                    }
                };
            if (parallel_env_index == parallel_stage_count) {
                translate_stage();
            } else {
                shader_translation_workers.QueueWork(std::move(translate_stage));
            }
        }
        // The GPU owner intentionally waits here. Workers see only immutable
        // host snapshots plus each environment's already-copied shader code;
        // no worker traverses the live GMMU/PTE table.
        shader_translation_workers.WaitForRequests();
        translation_drain.joined = true;
        if (auto* const owner_stage_costs =
                ::Eden::Performance::shader_miss_stage_active) {
            for (size_t index = 0; index < Maxwell::MaxShaderProgram; ++index) {
                if (key.unique_hashes[index] == 0) {
                    continue;
                }
                // These are CPU-work totals, matching the former serial keyed
                // timers. The enclosing miss cpu_ns remains the elapsed critical
                // path and therefore reflects the parallel overlap.
                owner_stage_costs->cfg_ns += parallel_stage_costs[index].cfg_ns;
                owner_stage_costs->ir_ns += parallel_stage_costs[index].ir_ns;
            }
        }
        for (size_t index = 0; index < Maxwell::MaxShaderProgram; ++index) {
            if (parallel_errors[index]) {
                try {
                    std::rethrow_exception(parallel_errors[index]);
                } catch (const std::out_of_range&) {
                    // The immutable snapshot can reject a valid owner-thread read.
                    throw ParallelGraphicsRetry{};
                }
            }
            if (key.unique_hashes[index] != 0 && !parallel_programs[index]) {
                throw ParallelGraphicsRetry{};
            }
        }
    } catch (const std::bad_alloc&) {
        // The drain guard has joined any accepted jobs before this handler.
        throw ParallelGraphicsRetry{};
    }
#endif

    for (size_t index = 0; index < Maxwell::MaxShaderProgram; ++index) {
        const bool is_emulated_stage = layer_source_program != nullptr &&
                                       index == static_cast<u32>(Maxwell::ShaderType::Geometry);
        if (key.unique_hashes[index] == 0 && is_emulated_stage) {
            auto topology = MaxwellToOutputTopology(key.state.topology);
            programs[index] = GenerateGeometryPassthrough(pools.inst, pools.block, host_info,
                                                          *layer_source_program, topology);
            continue;
        }
        if (key.unique_hashes[index] == 0) {
            continue;
        }
        Shader::Environment& env{*envs[env_index]};
        ++env_index;

#ifdef PS5_NATIVE
        if (parallel_translate_stages) {
            if (!uses_vertex_a || index != 1) {
                programs[index] = std::move(*parallel_programs[index]);
            } else {
                auto& program_va{programs[0]};
                auto program_vb{std::move(*parallel_programs[index])};
                programs[index] = MergeDualVertexPrograms(program_va, program_vb, env);
            }
        } else
#endif
        {
            const u32 cfg_offset{
                static_cast<u32>(env.StartAddress() + sizeof(Shader::ProgramHeader))};
            ::Eden::Performance::CachePhaseTimer cfg_stage_cost{
                ::Eden::Performance::CachePhase::ShaderCfg,
                ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)};
            auto cfg_cost = Eden::Performance::VulkanTimer(20);
            Shader::Maxwell::Flow::CFG cfg(env, pools.flow_block, cfg_offset, index == 0);
            cfg_cost.reset();
            cfg_stage_cost.Stop();
            if (!uses_vertex_a || index != 1) {
                // Normal path
                programs[index] = ([&] { auto cost = Eden::Performance::VulkanTimer(21); ::Eden::Performance::CachePhaseTimer stage_cost{::Eden::Performance::CachePhase::ShaderIr, ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)}; return TranslateProgram(pools.inst, pools.block, env, cfg, host_info); }());
            } else {
                // VertexB path when VertexA is present.
                auto& program_va{programs[0]};
                auto program_vb{([&] { auto cost = Eden::Performance::VulkanTimer(21); ::Eden::Performance::CachePhaseTimer stage_cost{::Eden::Performance::CachePhase::ShaderIr, ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)}; return TranslateProgram(pools.inst, pools.block, env, cfg, host_info); }())};
                programs[index] = MergeDualVertexPrograms(program_va, program_vb, env);
            }
        }

        // Avoid native subgroup shuffle for the known PositionXY fragment
        // pattern on non-NVIDIA drivers. Desktop/mobile preserve Eden #4503's
        // fail-closed skip. PS5 instead uses the newer upstream broadcast
        // fallback so the whole guest draw is not silently discarded.
        if (device.GetDriverID() != VK_DRIVER_ID_NVIDIA_PROPRIETARY &&
            Shader::Optimization::HasBrokenPattern(programs[index])) {
#ifdef PS5_NATIVE
            fragment_shuffle_fallback[index] = true;
            LOG_WARNING(Render_Vulkan,
                        "0x{:016x}: using PS5 fragment shuffle fallback",
                        key.unique_hashes[index]);
            static std::atomic<unsigned> fragment_shuffle_witness{};
            const unsigned fallback_witness =
                fragment_shuffle_witness.fetch_add(1, std::memory_order_relaxed) + 1;
            if (fallback_witness <= 8) {
                std::fprintf(stderr,
                             "EDEN_FRAGMENT_SHUFFLE_FALLBACK count=%u hash=0x%016llx\n",
                             fallback_witness,
                             static_cast<unsigned long long>(key.unique_hashes[index]));
            }
#else
            LOG_WARNING(Render_Vulkan,
                        "0x{:016x}: skipping fragment shuffle with known driver issue",
                        key.unique_hashes[index]);
            return nullptr;
#endif
        }

        if (Settings::values.dump_guest_shaders) {
            env.Dump(hash, key.unique_hashes[index]);
        }

        if (programs[index].info.requires_layer_emulation) {
            layer_source_program = &programs[index];
        }
    }
    if (uses_vertex_b) {
        EdenRecordAttributeless({key.unique_hashes[0], key.unique_hashes[1]}, programs[1].info);
    }
    // Only programs that will actually emit a host stage consume this set.
    std::array<Shader::IR::Program*, Maxwell::MaxShaderProgram> emitted_programs{};
    size_t emitted_count{};
    for (size_t index = uses_vertex_a && uses_vertex_b ? 1 : 0;
         index < Maxwell::MaxShaderProgram; ++index) {
        const bool emulated = layer_source_program != nullptr &&
                              index == static_cast<u32>(Maxwell::ShaderType::Geometry);
        if (key.unique_hashes[index] != 0 || emulated) {
            emitted_programs[emitted_count++] = &programs[index];
        }
    }
    Shader::Optimization::LimitPipelineSampledTextureArrays(
        std::span<Shader::IR::Program* const>{emitted_programs.data(), emitted_count}, host_info);
    std::array<const Shader::Info*, Maxwell::MaxShaderStage> infos{};
    std::array<vk::ShaderModule, Maxwell::MaxShaderStage> modules;

    const Shader::IR::Program* previous_stage{};
    Shader::Backend::Bindings binding;
    for (size_t index = uses_vertex_a && uses_vertex_b ? 1 : 0; index < Maxwell::MaxShaderProgram;
         ++index) {
        const bool is_emulated_stage = layer_source_program != nullptr &&
                                       index == static_cast<u32>(Maxwell::ShaderType::Geometry);
        if (key.unique_hashes[index] == 0 && !is_emulated_stage) {
            continue;
        }
        UNIMPLEMENTED_IF(index == 0);

        Shader::IR::Program& program{programs[index]};
        const size_t stage_index{index - 1};
        infos[stage_index] = &program.info;

        // Lichii 310cf974 / Bananza 040074A01BF12000:
        // an emulated passthrough geometry shader must not forward generic
        // outputs the preceding stage never writes. With the guest skip mask
        // left clear, 32 vec4 generics plus Position exceed AMD/RADV's
        // 128-component geometry output limit and can abort pipeline creation.
        // previous_stage has already passed ConvertLegacyToGeneric in the
        // preceding loop iteration, so compare against its final store map.
        if (program.is_geometry_passthrough && previous_stage != nullptr &&
            !host_info.support_geometry_shader_passthrough) {
            std::bitset<32> dropped;
            for (u32 generic = 0; generic < 32; ++generic) {
                if (program.info.passthrough.Generic(generic) &&
                    !previous_stage->info.stores.Generic(generic)) {
                    dropped.set(generic);
                }
            }
            if (dropped.any()) {
                for (Shader::IR::Block* const block : program.blocks) {
                    for (Shader::IR::Inst& inst : block->Instructions()) {
                        if (inst.GetOpcode() != Shader::IR::Opcode::SetAttribute) {
                            continue;
                        }
                        const auto attr = inst.Arg(0).Attribute();
                        if (!Shader::IR::IsGeneric(attr) ||
                            !dropped.test(Shader::IR::GenericAttributeIndex(attr))) {
                            continue;
                        }
                        inst.Invalidate();
                    }
                }
                for (u32 generic = 0; generic < 32; ++generic) {
                    if (!dropped.test(generic)) {
                        continue;
                    }
                    const size_t base =
                        static_cast<size_t>(Shader::IR::Attribute::Generic0X) +
                        static_cast<size_t>(generic) * 4;
                    for (size_t component = 0; component < 4; ++component) {
                        program.info.passthrough.mask[base + component] = false;
                        program.info.stores.mask[base + component] = false;
                    }
                }
            }
        }

        const auto runtime_info{MakeRuntimeInfo(programs, key, program, previous_stage, device)};
        ConvertLegacyToGeneric(program, runtime_info);
        auto emit_profile = profile;
#ifdef PS5_NATIVE
        emit_profile.has_broken_spirv_fragment_shuffle = fragment_shuffle_fallback[index];
#endif
        const std::vector<u32> code{([&] { auto cost = Eden::Performance::VulkanTimer(22); ::Eden::Performance::CachePhaseTimer stage_cost{::Eden::Performance::CachePhase::ShaderSpirv, ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)}; return EmitSPIRV(emit_profile, runtime_info, program, binding); }())};
        device.SaveShader(code);
        modules[stage_index] = ([&] { auto cost = Eden::Performance::VulkanTimer(23); ::Eden::Performance::CachePhaseTimer stage_cost{::Eden::Performance::CachePhase::ShaderModule, ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)}; return BuildShader(device, code); }());

        // Text log + .spv dump. Text log is gated by gpu_log_level != Off; .spv dump
        // is independent and gated only by gpu_log_shader_dumps.
        const bool should_log = GPU::Logging::IsActive();
        const bool should_dump = Settings::values.gpu_log_shader_dumps.GetValue();
        if (should_log || should_dump) {
            static constexpr std::array stage_names{"vertex", "tess_control", "tess_eval", "geometry", "fragment"};
            const std::string shader_name = fmt::format("shader_{:016x}_{}", key.unique_hashes[index], stage_names[stage_index]);
            if (should_log) {
                const std::string shader_info = fmt::format("SPIR-V size: {} bytes, hash: {:016x}",
                    code.size() * sizeof(u32), key.unique_hashes[index]);
                GPU::Logging::GPULogger::GetInstance().LogShaderCompilation(shader_name, shader_info);
            }
            if (should_dump) {
                GPU::Logging::DumpSpirvShader(key.unique_hashes[index],
                                              std::span<const u32>(code.data(), code.size()));
            }
        }

        if (device.HasDebuggingToolAttached()) {
            const std::string name{fmt::format("Shader {:016x}", key.unique_hashes[index])};
            modules[stage_index].SetObjectNameEXT(name.c_str());
        }
        previous_stage = &program;
    }
    Common::ThreadWorker* const thread_worker{build_in_parallel ? &workers : nullptr};
    return std::make_unique<GraphicsPipeline>(
        scheduler, buffer_cache, texture_cache, vulkan_pipeline_cache, &shader_notify, device,
        descriptor_pool, guest_descriptor_queue, descriptor_buffer_ring, thread_worker, statistics,
        render_pass_cache, key, std::move(modules), infos);

} catch (const Shader::Exception& exception) {
#ifdef PS5_NATIVE
    // A deterministic bindless IR cycle cannot recover two seconds later
    // with an unchanged shader key. Only the matching rejection is skipped;
    // all other failures retain their bounded retry.
    GuestShaderRetryPolicy::ObserveFailure(exception.what());
    // Retain NS1 guest translation failures; native Ampere has its own
    // authenticated diagnostics. Never spend the cap on unrelated NS2 titles.
    // The Nov 24 FC27 trace built four of the exact pipeline keys that
    // rejected on Dec 14. Pipeline hashes alone cannot identify the failing
    // guest stage or its Phi operands. In an EXISTING detailed-log session,
    // reuse the established .ash dump owner only for the first 16 NS1 shader
    // translation failures per pipeline cache. Quiet release and NS2-native
    // behavior stay unchanged; no dump is attempted on the hot draw path.
    bool capture_failed_ns1_shader{};
    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed) &&
        !Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
             .CaptureGraphicsTicket(maxwell3d)) {
        ReportNativeShaderException(shader_error_receipts, "graphics", key.Hash(), exception);
        capture_failed_ns1_shader =
            shader_error_receipts.load(std::memory_order_relaxed) <= 16;
    }
    // A failed shader is not retried just for diagnostics. CFG and .ash
    // recording happen only on explicit debug opt-in or this bounded,
    // already-detailed failure path; errors never replace the real failure.
    if (Settings::values.dump_guest_shaders || capture_failed_ns1_shader) {
        try {
#endif
    auto hash = key.Hash();
    size_t env_index{0};
    for (size_t index = 0; index < Maxwell::MaxShaderProgram; ++index) {
        if (key.unique_hashes[index] == 0) {
            continue;
        }
        Shader::Environment& env{*envs[env_index]};
        ++env_index;

        const u32 cfg_offset{static_cast<u32>(env.StartAddress() + sizeof(Shader::ProgramHeader))};
        ::Eden::Performance::CachePhaseTimer cfg_stage_cost{
            ::Eden::Performance::CachePhase::ShaderCfg,
            ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)};
        auto cfg_cost = Eden::Performance::VulkanTimer(20);
        Shader::Maxwell::Flow::CFG cfg(env, pools.flow_block, cfg_offset, index == 0);
        cfg_cost.reset();
        cfg_stage_cost.Stop();
        env.Dump(hash, key.unique_hashes[index]);
#ifdef PS5_NATIVE
        if (capture_failed_ns1_shader) {
            std::printf("EDEN_VULKAN_FAILED_SHADER_STAGE key=%016llx stage=%zu shader=%016llx\n",
                        static_cast<unsigned long long>(hash), index,
                        static_cast<unsigned long long>(key.unique_hashes[index]));
        }
#endif
    }
#ifdef PS5_NATIVE
        } catch (const std::exception& dump_error) {
            // Preserve the original shader failure even if the diagnostic
            // CFG pass or the dump file itself fails.
            LOG_WARNING(Render_Vulkan, "Failed shader diagnostic dump: {}", dump_error.what());
        } catch (...) {
            LOG_WARNING(Render_Vulkan, "Failed shader diagnostic dump: unknown exception");
        }
    }
#endif
    LOG_ERROR(Render_Vulkan, "{}", exception.what());
    return nullptr;
}
#ifdef PS5_NATIVE
catch (const std::exception& exception) {
    // Native Ampere lowerers, GMMU adapters and SPIR-V helpers may reject
    // unimplemented guest instruction forms with std::runtime_error rather
    // than Shader::Exception. A failed guest draw must not escape the GPU
    // owner thread. The RAII native scope belongs to the outer call and
    // remains active throughout this synchronous translation.
    // Do not swallow or change the historical Switch 1 error path.
    if (!Shader::Ampere::NativeSpirvCbufBoundsActive())
        throw;
    LOG_WARNING(Render_Vulkan, "NS2 native graphics shader rejected: {}",
                exception.what());
    return nullptr;
}
#endif

std::unique_ptr<GraphicsPipeline> PipelineCache::CreateGraphicsPipeline() {
    auto timer = Eden::Performance::VulkanTimer(17);
#ifdef PS5_NATIVE
    // Reserve priority before guest shader environment reads and pool reset.
    // The inner translation scope overlaps this reservation, so there is no
    // idle gap for speculative Vulkan optimization before the first-use build.
    GraphicsTranslationPriorityScope first_use_preparation_priority{true};
#endif
#ifdef PS5_NATIVE
    // Research-only real GPU bridge: feed the maintained Vulkan
    // CFG -> IR -> SPIR-V -> GraphicsPipeline builder with *translated*
    // Maxwell-compatible instructions, never raw 128-bit Ampere words.
    const auto ticket =
        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
            .CaptureGraphicsTicket(maxwell3d);
    if (ticket) {
        auto native_translation_cache =
            Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                .AcquireGraphicsTranslationCache(maxwell3d, *ticket);
        if (!native_translation_cache) return nullptr;
        // A stale key or program reconfiguration must not bypass the
        // pre-capture stage guard. Check the exact stages in this key.
        u32 keyed_stages{};
        for (std::size_t i = 0; i < graphics_key.unique_hashes.size(); ++i) {
            if (graphics_key.unique_hashes[i])
                keyed_stages |= u32{1} << i;
        }
        const bool mesh_control = (maxwell3d->regs.reg_array[0x114c / 4] & 1U) != 0;
        const bool has_task = Shader::Ampere::NativeMeshTaskPresent(
            keyed_stages, mesh_control);
        if (!Shader::Ampere::NativeMeshGraphicsStageMaskSupported(
                keyed_stages, mesh_control))
            return nullptr;
        // Preserve each absolute C797 program address across compilation.
        // The legacy Maxwell program-region register is not its owner.
        std::array<GPUVAddr, Maxwell::MaxShaderProgram> captured_addresses{};
        std::array<Shader::Environment*, Maxwell::MaxShaderProgram> ptrs{};
        std::vector<std::unique_ptr<Shader::Environment>> native_envs;
        native_envs.reserve(Maxwell::MaxShaderProgram);
        std::size_t active{};
        for (std::size_t i = 0; i < graphics_key.unique_hashes.size(); ++i) {
            if (!graphics_key.unique_hashes[i]) continue;
            if (i >= 6) return nullptr;
            const auto stage = mesh_control && i == 1
                ? (has_task ? Shader::Stage::Task : Shader::Stage::Mesh)
                : mesh_control && i == 2 ? Shader::Stage::Mesh
                : i == 0 ? Shader::Stage::VertexA
                : Shader::StageFromIndex(i - 1);
            const u32 physical_bank = mesh_control &&
                (stage == Shader::Stage::Task || stage == Shader::Stage::Mesh)
                    ? Shader::Ampere::NativeMeshSlotCbufBank(stage, has_task)
                    : Shader::Ampere::NativeGraphicsCbufBank(stage);
            const auto& program = maxwell3d->regs.pipelines[i];
            const auto address = Shader::Ampere::NativeGraphicsProgramAddress(
                program.reserved[0], program.reserved[1]);
            if (!gpu_memory->IsFullyMappedRange(address, 0x80))
                return nullptr;
            captured_addresses[i] = address;
            auto original = std::make_unique<GraphicsEnvironment>(
                *maxwell3d, *gpu_memory,
                static_cast<Maxwell::ShaderType>(i), address, 0);
            const VideoCommon::Ns2GraphicsCbufContext cbuf_context{
                gpu_memory, maxwell3d, physical_bank};
            auto adapted = VideoCommon::CreateNs2GraphicsShaderEnvironment(
                *gpu_memory, std::move(original), address,
                static_cast<u32>(stage), native_translation_cache.get(),
                &cbuf_context);
            if (!adapted || !Service::Nvidia::Devices::NativeGpuChannelRegistry::
                                Instance().IsGraphicsCurrent(maxwell3d, *ticket))
                return nullptr;
            // Shader key and translated stream must refer to exactly the
            // same guest bytes. A GMMU remap between key and build aborts.
            // The factory above only creates NativeMaxwellEnvironment; avoid
            // enabling RTTI in the PS5 video_core compilation profile.
            const auto* native_env =
                static_cast<const Shader::Ampere::NativeMaxwellEnvironment*>(
                    adapted.get());
            if (!native_env ||
                native_env->Image().diagnostic_cache_key != graphics_key.unique_hashes[i])
                return nullptr;
            ptrs[active++] = adapted.get();
            native_envs.emplace_back(std::move(adapted));
        }
        main_pools.ReleaseContents();
        // The graphics builder emits SPIR-V synchronously on this thread,
        // including the merged VertexA/B stage. Native-only bounds must not
        // leak into later Switch 1 draws or unrelated compiler workers.
        Shader::Ampere::NativeSpirvCbufBoundsScope native_bounds;
        auto pipeline = CreateGraphicsPipeline(
            main_pools, graphics_key,
            std::span<Shader::Environment* const>{ptrs.data(), active}, nullptr, true, false);
        auto& registry = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
        if (!pipeline || !registry.IsGraphicsCurrent(maxwell3d, *ticket))
            return nullptr;
        // The compiler may have spent substantial time on CFG/IR/SPIR-V.
        // Guest code, stage enables, or per-stage base offsets can change
        // without advancing the channel epoch. Refuse a pipeline assembled
        // from old source even when its diagnostic hash matched at entry.
        u32 live_stages{};
        for (std::size_t i = 0; i < graphics_key.unique_hashes.size(); ++i) {
            if (maxwell3d->regs.IsShaderConfigEnabled(i) &&
                (i != 5 || maxwell3d->regs.rasterize_enable))
                live_stages |= u32{1} << i;
        }
        const u32 live_executable_stages =
            mesh_control ? live_stages & ~(1U << 4) : live_stages;
        if (live_executable_stages != keyed_stages ||
            ((maxwell3d->regs.reg_array[0x114c / 4] & 1U) != 0) != mesh_control)
            return nullptr;
        for (std::size_t i = 0; i < graphics_key.unique_hashes.size(); ++i) {
            if (!graphics_key.unique_hashes[i]) continue;
            const auto& program = maxwell3d->regs.pipelines[i];
            if (Shader::Ampere::NativeGraphicsProgramAddress(
                    program.reserved[0], program.reserved[1]) != captured_addresses[i])
                return nullptr;
            const auto stage = mesh_control && i == 1
                ? (has_task ? Shader::Stage::Task : Shader::Stage::Mesh)
                : mesh_control && i == 2 ? Shader::Stage::Mesh
                : i == 0 ? Shader::Stage::VertexA
                : Shader::StageFromIndex(i - 1);
            const u32 physical_bank = mesh_control &&
                (stage == Shader::Stage::Task || stage == Shader::Stage::Mesh)
                    ? Shader::Ampere::NativeMeshSlotCbufBank(stage, has_task)
                    : Shader::Ampere::NativeGraphicsCbufBank(stage);
            const VideoCommon::Ns2GraphicsCbufContext cbuf_context{
                gpu_memory, maxwell3d, physical_bank};
            // Capture reauthenticates all native 128-bit instructions and
            // indirect BRX CBUF targets on every cache hit. No title hacks.
            const auto verified = VideoCommon::CaptureNs2GraphicsShaderFromGpu(
                *gpu_memory, captured_addresses[i],
                static_cast<u32>(stage), native_translation_cache.get(),
                &cbuf_context);
            if (!verified.Ready() ||
                verified.image.diagnostic_cache_key !=
                    graphics_key.unique_hashes[i] ||
                !registry.IsGraphicsCurrent(maxwell3d, *ticket))
                return nullptr;
        }
        // NS2 translated shader keys/layouts are deliberately never
        // serialized into the NS1 disk shader cache.
        return pipeline;
    }
#endif
    GraphicsEnvironments environments;
    // Preparing guest shader environments is distinct from CFG/IR/SPIR-V
    // translation. Keep GPU-thread ownership and source read order unchanged.
    // Quiet release does not read a clock or update counters.
    {
        ::Eden::Performance::CachePhaseTimer environment_cost{
            ::Eden::Performance::CachePhase::GraphicsShaderEnvironment,
            ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)};
        GetGraphicsEnvironments(environments, graphics_key.unique_hashes);
    }

    ([&] { auto cost = Eden::Performance::VulkanTimer(19); ::Eden::Performance::CachePhaseTimer stage_cost{::Eden::Performance::CachePhase::ShaderPoolReset, ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)}; return main_pools.ReleaseContents(); }());
#ifdef PS5_NATIVE
    bool parallel_translate_stages{};
    const size_t shader_stage_count = std::count_if(
        graphics_key.unique_hashes.begin(), graphics_key.unique_hashes.end(),
        [](u64 hash) { return hash != 0; });
    if (shader_stage_count >= 2) {
        // Lichii upstream bound: flushing at most 4 MiB keeps this owner-thread
        // operation cheaper than serializing multiple expensive IR translations.
        constexpr u64 MaxFlushedTexturePoolBytes = u64{4} << 20;
        const auto& tex_header = maxwell3d->regs.tex_header;
        const u64 pool_bytes =
            (u64{static_cast<u32>(tex_header.limit)} + 1) *
            sizeof(Tegra::Texture::TICEntry);
        const GPUVAddr pool_base = tex_header.Address();
        const u64 last_offset = pool_bytes - 1;
        if (pool_bytes <= MaxFlushedTexturePoolBytes &&
            pool_base <= std::numeric_limits<GPUVAddr>::max() - last_offset) {
            const GPUVAddr pool_last = pool_base + last_offset;
            if (gpu_memory->IsWithinGPUAddressRange(pool_last)) {
                // Full TIC/CBUF byte snapshots are built inside
                // CreateGraphicsPipeline on the GPU owner before queueing work.
                parallel_translate_stages = true;
            }
        }
    }
    // Keep the original cached shader bytes and pristine environment state for a
    // single serial retry. Workers can mutate their environment's lookup caches.
    std::optional<GraphicsEnvironments> parallel_environments;
    if (parallel_translate_stages) {
        try {
            parallel_environments.emplace();
            parallel_environments->envs = environments.envs;
            size_t active{};
            for (size_t index = 0; index < Maxwell::MaxShaderProgram; ++index) {
                if (graphics_key.unique_hashes[index] != 0) {
                    parallel_environments->env_ptrs[active++] =
                        &parallel_environments->envs[index];
                }
            }
        } catch (const std::bad_alloc&) {
            parallel_environments.reset();
        }
    }
    // Only the detailed NS1 shader exception path increments this receipt.
    const unsigned shader_rejections_before =
        shader_error_receipts.load(std::memory_order_relaxed);
    std::unique_ptr<GraphicsPipeline> pipeline;
    if (parallel_environments) {
        try {
            pipeline = CreateGraphicsPipeline(main_pools, graphics_key,
                                              parallel_environments->Span(), nullptr, true, true);
        } catch (const ParallelGraphicsRetry&) {
            parallel_environments.reset();
        }
    }
    if (!parallel_environments) {
        pipeline = CreateGraphicsPipeline(main_pools, graphics_key, environments.Span(),
                                          nullptr, true, false);
    }
    if (!pipeline &&
        ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)) {
        const unsigned shader_rejections_after =
            shader_error_receipts.load(std::memory_order_relaxed);
        SaveFailedNs1ShaderEnvironmentReplay(
            graphics_key, parallel_environments ? *parallel_environments : environments,
            pipeline_cache_filename, shader_rejections_before,
            shader_rejections_after, CACHE_VERSION);
    }
    auto& serialized_environments = parallel_environments ? *parallel_environments : environments;
#else
    auto pipeline{
        CreateGraphicsPipeline(main_pools, graphics_key, environments.Span(), nullptr, true)};
    auto& serialized_environments = environments;
#endif
    if (!pipeline || pipeline_cache_filename.empty()) {
        return pipeline;
    }
#ifdef PS5_NATIVE
    // Cache persistence is optional to running this shader. A rejected
    // serializer job must not discard an otherwise usable Vulkan pipeline.
    try {
#endif
    serialization_thread.QueueWork([this, key = graphics_key, envs = std::move(serialized_environments.envs)] {
        boost::container::static_vector<const GenericEnvironment*, Maxwell::MaxShaderProgram>
            env_ptrs;
        for (size_t index = 0; index < Maxwell::MaxShaderProgram; ++index) {
            if (key.unique_hashes[index] != 0) {
                env_ptrs.push_back(&envs[index]);
            }
        }
        SerializePipeline(key, env_ptrs, pipeline_cache_filename, CACHE_VERSION);
    });
#ifdef PS5_NATIVE
    } catch (const std::exception& error) {
        LOG_WARNING(Render_Vulkan, "Graphics shader cache write not queued: {}", error.what());
    } catch (...) {
        LOG_WARNING(Render_Vulkan, "Graphics shader cache write not queued: unknown exception");
    }
#endif
    QueueVulkanPipelineCacheFlush();
    return pipeline;
}

std::unique_ptr<ComputePipeline> PipelineCache::CreateComputePipeline(
    const ComputePipelineCacheKey& key, const ShaderInfo* shader) {
    auto timer = Eden::Performance::VulkanTimer(17);
#ifdef PS5_NATIVE
    // Count compute environment setup and shader pool reset as foreground
    // work, not only the downstream CFG/IR/SPIR-V translation.
    ComputeTranslationPriorityScope first_use_preparation_priority{true};
#endif
    const GPUVAddr program_base{kepler_compute->regs.code_loc.Address()};
    const auto& qmd{kepler_compute->launch_description};
    ComputeEnvironment env{*kepler_compute, *gpu_memory, program_base, qmd.program_start};
    env.SetCachedSize(shader->size_bytes);

    ([&] { auto cost = Eden::Performance::VulkanTimer(19); ::Eden::Performance::CachePhaseTimer stage_cost{::Eden::Performance::CachePhase::ShaderPoolReset, ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)}; return main_pools.ReleaseContents(); }());
    auto pipeline{CreateComputePipeline(main_pools, key, env, nullptr, true)};
    if (!pipeline || pipeline_cache_filename.empty()) {
        return pipeline;
    }
#ifdef PS5_NATIVE
    // Cache persistence is optional to running this shader. A rejected
    // serializer job must not discard an otherwise usable Vulkan pipeline.
    try {
#endif
    serialization_thread.QueueWork([this, key, env_ = std::move(env)] {
        SerializePipeline(key, std::array<const GenericEnvironment*, 1>{&env_},
                          pipeline_cache_filename, CACHE_VERSION);
    });
#ifdef PS5_NATIVE
    } catch (const std::exception& error) {
        LOG_WARNING(Render_Vulkan, "Compute shader cache write not queued: {}", error.what());
    } catch (...) {
        LOG_WARNING(Render_Vulkan, "Compute shader cache write not queued: unknown exception");
    }
#endif
    QueueVulkanPipelineCacheFlush();
    return pipeline;
}

std::unique_ptr<ComputePipeline> PipelineCache::CreateComputePipeline(
    ShaderPools& pools, const ComputePipelineCacheKey& key, Shader::Environment& env,
    PipelineStatistics* statistics, bool build_in_parallel) try {
#ifdef PS5_NATIVE
    // Count cold shader translation as foreground work. The pipeline
    // constructor separately counts the queued driver build; both stages
    // now prevent speculative graphics optimization from competing.
    ComputeTranslationPriorityScope translation_priority{build_in_parallel};
#endif
    auto hash = key.Hash();
    if (device.HasBrokenCompute()) {
        LOG_ERROR(Render_Vulkan, "Skipping {:#016x}", hash);
        return nullptr;
    }

    LOG_DEBUG(Render_Vulkan, "{:#016x}", hash);

    ::Eden::Performance::CachePhaseTimer cfg_stage_cost{
        ::Eden::Performance::CachePhase::ShaderCfg,
        ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)};
    auto cfg_cost = Eden::Performance::VulkanTimer(20);
        Shader::Maxwell::Flow::CFG cfg{env, pools.flow_block, env.StartAddress()};
        cfg_cost.reset();
        cfg_stage_cost.Stop();

    // Dump it before error.
    if (Settings::values.dump_guest_shaders) {
        env.Dump(hash, key.unique_hash);
    }

    auto program{([&] { auto cost = Eden::Performance::VulkanTimer(21); ::Eden::Performance::CachePhaseTimer stage_cost{::Eden::Performance::CachePhase::ShaderIr, ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)}; return TranslateProgram(pools.inst, pools.block, env, cfg, host_info); }())};
    const VkDriverIdKHR driver_id = device.GetDriverID();
    const bool needs_shared_mem_clamp =
        driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY ||
        driver_id == VK_DRIVER_ID_ARM_PROPRIETARY;
    const u32 max_shared_memory = device.GetMaxComputeSharedMemorySize();
    if (needs_shared_mem_clamp && program.shared_memory_size > max_shared_memory) {
        LOG_WARNING(Render_Vulkan,
                    "Compute shader {:#016x} requests {}KB shared memory but device max is {}KB - clamping",
                    key.unique_hash,
                    program.shared_memory_size / 1024,
                    max_shared_memory / 1024);
        program.shared_memory_size = max_shared_memory;
    }
    Shader::Optimization::LimitSampledTextureArrays(program, host_info);
    std::vector<u32> code{([&] { auto cost = Eden::Performance::VulkanTimer(22); ::Eden::Performance::CachePhaseTimer stage_cost{::Eden::Performance::CachePhase::ShaderSpirv, ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)}; return EmitSPIRV(profile, program); }())};
    device.SaveShader(code);
    vk::ShaderModule spv_module{([&] { auto cost = Eden::Performance::VulkanTimer(23); ::Eden::Performance::CachePhaseTimer stage_cost{::Eden::Performance::CachePhase::ShaderModule, ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)}; return BuildShader(device, code); }())};

    // Text log + .spv dump. Same split as the graphics path.
    const bool should_log = GPU::Logging::IsActive();
    const bool should_dump = Settings::values.gpu_log_shader_dumps.GetValue();
    if (should_log || should_dump) {
        const std::string shader_name = fmt::format("shader_{:016x}_compute", key.unique_hash);
        if (should_log) {
            const std::string shader_info = fmt::format("SPIR-V size: {} bytes, hash: {:016x}",
                code.size() * sizeof(u32), key.unique_hash);
            GPU::Logging::GPULogger::GetInstance().LogShaderCompilation(shader_name, shader_info);
        }
        if (should_dump) {
            GPU::Logging::DumpSpirvShader(key.unique_hash,
                                          std::span<const u32>(code.data(), code.size()));
        }
    }

    if (device.HasDebuggingToolAttached()) {
        const auto name{fmt::format("Shader {:016x}", key.unique_hash)};
        spv_module.SetObjectNameEXT(name.c_str());
    }
    Common::ThreadWorker* const thread_worker{build_in_parallel ? &workers : nullptr};
    const Shader::Info info{std::move(program.info)};
    if (!thread_worker) {
        program = {};
        code = std::vector<u32>{};
        pools.flow_block.Free();
        pools.block.Free();
        pools.inst.Free();
    }
#ifdef PS5_NATIVE
    auto result = std::make_unique<ComputePipeline>(device, scheduler, vulkan_pipeline_cache, descriptor_pool,
                                                    guest_descriptor_queue, descriptor_buffer_ring,
                                                    thread_worker, statistics,
                                                    &shader_notify, info, std::move(spv_module),
                                                    key.unique_hash);
    // The shader stage hash is not the compute CACHE key: include workgroup
    // sizes and shared memory for correlation with S01's exact key.Hash().
    result->SetDiagnosticCacheKeyHash(key.Hash());
    return result;
#else
    return std::make_unique<ComputePipeline>(device, scheduler, vulkan_pipeline_cache, descriptor_pool,
                                             guest_descriptor_queue, descriptor_buffer_ring,
                                             thread_worker, statistics,
                                             &shader_notify, info, std::move(spv_module),
                                             key.unique_hash);
#endif

} catch (const Shader::Exception& exception) {
#ifdef PS5_NATIVE
    GuestShaderRetryPolicy::ObserveFailure(exception.what());
    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)) {
        ReportNativeShaderException(shader_error_receipts, "compute", key.Hash(), exception);
        // Compute has a single known stage; the ordinary .ash dump happens
        // before translation only when explicitly enabled. Record the first
        // 16 rejected NS1 stages for offline Phi/cycle replay, not every draw.
        if (!Settings::values.dump_guest_shaders &&
            shader_error_receipts.load(std::memory_order_relaxed) <= 16) {
            try {
                env.Dump(key.Hash(), key.unique_hash);
                std::printf("EDEN_VULKAN_FAILED_SHADER_STAGE key=%016llx stage=compute shader=%016llx\n",
                            static_cast<unsigned long long>(key.Hash()),
                            static_cast<unsigned long long>(key.unique_hash));
            } catch (const std::exception& dump_error) {
                LOG_WARNING(Render_Vulkan, "Failed compute shader diagnostic dump: {}",
                            dump_error.what());
            } catch (...) {
                LOG_WARNING(Render_Vulkan, "Failed compute shader diagnostic dump: unknown exception");
            }
        }
    }
#endif
    LOG_ERROR(Render_Vulkan, "{}", exception.what());
    return nullptr;
}

void PipelineCache::SerializeVulkanPipelineCache(const std::filesystem::path& filename,
                                                 const vk::PipelineCache& pipeline_cache,
                                                 u32 cache_version) {
    auto timer = Eden::Performance::VulkanTimer(18);
#ifdef PS5_NATIVE
    // A soft rejection must re-arm the existing GPU-owner quota. Only a
    // complete, compatible and installed snapshot is a successful save.
    struct SaveReceipt {
        std::atomic_bool& failed;
        bool saved{};
        ~SaveReceipt() {
            if (!saved) failed.store(true, std::memory_order_release);
        }
    } receipt{flush_worker_failed};
    // Keep shutdown and background saves serialized, including the read.
    static std::mutex save_mutex;
    std::unique_lock<std::mutex> save_lock;
    std::filesystem::path staging;
    bool staging_started{};
    try {
        save_lock = std::unique_lock{save_mutex};
        size_t cache_size = 0;
        std::vector<char> cache_data;
        if (!pipeline_cache || pipeline_cache.Read(&cache_size, nullptr) != VK_SUCCESS ||
            cache_size < kNativeDriverCacheHeaderSize) {
            throw std::runtime_error("Driver cache size query failed or returned a short header");
        }
        if (cache_size > kNativeDriverCacheStagingLimit) {
            throw std::runtime_error("Driver cache exceeds native staging budget");
        }
        cache_data.resize(cache_size);
        // Encore deliberately rejects VK_INCOMPLETE, even with usable
        // bytes: an overtaken read must not replace the complete checkpoint.
        if (pipeline_cache.Read(&cache_size, cache_data.data()) != VK_SUCCESS ||
            cache_size < kNativeDriverCacheHeaderSize || cache_size > cache_data.size()) {
            throw std::runtime_error("Driver cache snapshot incomplete or invalid");
        }
        // Enforce the same identity contract as LoadVulkanPipelineCache,
        // before opening the staging file or changing the last good cache.
        std::array<unsigned char, kNativeDriverCacheHeaderSize> driver_header{};
        std::copy_n(cache_data.begin(), driver_header.size(), driver_header.begin());
        if (!NativeDriverCacheHeaderMatches(driver_header, device.GetPhysical().GetProperties())) {
            throw std::runtime_error("Driver cache snapshot has an incompatible header");
        }
        staging = filename;
        staging += ".new";
        std::ofstream file;
        file.exceptions(std::ios::failbit | std::ios::badbit);
        staging_started = true;
        file.open(staging, std::ios::binary | std::ios::trunc);
        file.write(VULKAN_CACHE_MAGIC_NUMBER.data(), VULKAN_CACHE_MAGIC_NUMBER.size())
            .write(reinterpret_cast<const char*>(&cache_version), sizeof(cache_version));
        file.write(cache_data.data(), static_cast<std::streamsize>(cache_size));
        file.flush();
        file.close();
        std::error_code rename_error;
        std::filesystem::rename(staging, filename, rename_error);
        if (rename_error) {
            std::error_code cleanup_error;
            std::filesystem::remove(staging, cleanup_error);
            staging_started = false;
            throw std::runtime_error("Driver cache rename failed");
        }
        last_cache_size.store(cache_size, std::memory_order_relaxed);
        receipt.saved = true;
        // Preserve the launcher/services success marker. Diagnostics are
        // not part of the save receipt and cannot invalidate a saved file.
        try {
            LOG_INFO(Render_Vulkan, "Saved PS5 driver pipeline cache atomically: {}",
                     Common::FS::PathToUTF8String(filename));
        } catch (...) {
        }
    } catch (const std::exception& error) {
        if (staging_started) {
            std::error_code cleanup_error;
            std::filesystem::remove(staging, cleanup_error);
        }
        // Cache saving is optional, including at shutdown after allocation
        // failure. A failed warning must not terminate the process.
        try {
            LOG_WARNING(Common_Filesystem, "Retained old driver cache after failed save: {}", error.what());
        } catch (...) {
        }
    }
#else
    try {
        std::ofstream file(filename, std::ios::binary);
        file.exceptions(std::ifstream::failbit);
        if (!file.is_open())
            return;
        file.write(VULKAN_CACHE_MAGIC_NUMBER.data(), VULKAN_CACHE_MAGIC_NUMBER.size())
            .write(reinterpret_cast<const char*>(&cache_version), sizeof(cache_version));
        size_t cache_size = 0;
        std::vector<char> cache_data;
        if (pipeline_cache) {
            pipeline_cache.Read(&cache_size, nullptr);
            cache_data.resize(cache_size);
            pipeline_cache.Read(&cache_size, cache_data.data());
        }
        file.write(cache_data.data(), cache_size);
    } catch (const std::ios_base::failure& error) {
        LOG_ERROR(Common_Filesystem, "{}", error.what());
    }
#endif
}

vk::PipelineCache PipelineCache::LoadVulkanPipelineCache(const std::filesystem::path& filename,
                                                         u32 expected_cache_version) {
    const auto create_pipeline_cache = [this](size_t data_size, const void* data) {
        VkPipelineCacheCreateInfo pipeline_cache_ci = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .initialDataSize = data_size,
            .pInitialData = data};
        try {
            return device.GetLogical().CreatePipelineCache(pipeline_cache_ci);
        } catch (const std::exception& error) {
            if (data_size == 0) throw;
            LOG_WARNING(Render_Vulkan,
                        "Ignoring incompatible driver pipeline cache: {}", error.what());
            pipeline_cache_ci.initialDataSize = 0;
            pipeline_cache_ci.pInitialData = nullptr;
            return device.GetLogical().CreatePipelineCache(pipeline_cache_ci);
        }
    };
    try {
        std::ifstream file(filename, std::ios::binary | std::ios::ate);
        if (!file.is_open()) {
            return create_pipeline_cache(0, nullptr);
        }
        file.exceptions(std::ifstream::failbit);
        const auto end{file.tellg()};
        file.seekg(0, std::ios::beg);

        std::array<char, 8> magic_number;
        u32 cache_version;
#ifdef EDEN_NS2_PIPELINE_CACHE_GUARD
        // Reject truncated (including failed tellg) Vulkan driver cache headers
        // before reading or subtracting an unsigned header size.
        if (end < std::streampos{static_cast<std::streamoff>(
                      magic_number.size() + sizeof(cache_version))}) {
            file.close();
            LOG_WARNING(Common_Filesystem, "Short Vulkan driver cache; rebuilding fresh");
            Common::FS::RemoveFile(filename);
            return create_pipeline_cache(0, nullptr);
        }
#endif
        file.read(magic_number.data(), magic_number.size())
            .read(reinterpret_cast<char*>(&cache_version), sizeof(cache_version));
        if (magic_number != VULKAN_CACHE_MAGIC_NUMBER || cache_version != expected_cache_version) {
            file.close();
            if (Common::FS::RemoveFile(filename)) {
                if (magic_number != VULKAN_CACHE_MAGIC_NUMBER) {
                    LOG_ERROR(Common_Filesystem, "Invalid Vulkan driver pipeline cache file");
                }
                if (cache_version != expected_cache_version) {
                    LOG_INFO(Common_Filesystem, "Deleting old Vulkan driver pipeline cache");
                }
            } else {
                LOG_ERROR(Common_Filesystem,
                          "Invalid Vulkan pipeline cache file and failed to delete it in \"{}\"",
                          Common::FS::PathToUTF8String(filename));
            }
            return create_pipeline_cache(0, nullptr);
        }

        static constexpr size_t header_size = magic_number.size() + sizeof(cache_version);
        const size_t cache_size = static_cast<size_t>(end) - header_size;
#ifdef PS5_NATIVE
        if (cache_size < kNativeDriverCacheHeaderSize ||
            cache_size > kNativeDriverCacheStagingLimit) {
            LOG_WARNING(Render_Vulkan, "Driver cache payload outside native staging bounds: {}", cache_size);
            return create_pipeline_cache(0, nullptr);
        }
        std::array<unsigned char, kNativeDriverCacheHeaderSize> driver_header{};
        file.read(reinterpret_cast<char*>(driver_header.data()), driver_header.size());
        if (!NativeDriverCacheHeaderMatches(driver_header, device.GetPhysical().GetProperties())) {
            LOG_WARNING(Render_Vulkan, "Driver cache header incompatible; using fresh driver cache");
            return create_pipeline_cache(0, nullptr);
        }
        file.seekg(static_cast<std::streamoff>(header_size), std::ios::beg);
        std::vector<char> cache_data;
        try {
            cache_data.resize(cache_size);
        } catch (const std::bad_alloc&) {
            LOG_WARNING(Render_Vulkan, "Driver cache allocation failed; using fresh driver cache");
            return create_pipeline_cache(0, nullptr);
        }
#else
        std::vector<char> cache_data(cache_size);
#endif
        file.read(cache_data.data(), cache_size);

        LOG_INFO(Render_Vulkan,
                 "Loaded Vulkan driver pipeline cache: ", Common::FS::PathToUTF8String(filename));

        return create_pipeline_cache(cache_size, cache_data.data());

    } catch (const std::ios_base::failure& e) {
        LOG_ERROR(Common_Filesystem, "{}", e.what());
        if (!Common::FS::RemoveFile(filename)) {
            LOG_ERROR(Common_Filesystem, "Failed to delete Vulkan driver pipeline cache file {}",
                      Common::FS::PathToUTF8String(filename));
        }

        return create_pipeline_cache(0, nullptr);
    }
}

} // namespace Vulkan
