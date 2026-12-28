// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <type_traits>
#include "common/container/unordered_map.h"
#include <vector>

#include "common/common_types.h"
#include "common/thread_worker.h"
#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/frontend/ir/value.h"
#include "shader_recompiler/frontend/maxwell/control_flow.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/object_pool.h"
#include "shader_recompiler/profile.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/host1x/gpu_device_memory_manager.h"
#include "video_core/renderer_vulkan/fixed_pipeline_state.h"
#include "video_core/renderer_vulkan/vk_buffer_cache.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_graphics_pipeline.h"
#include "video_core/renderer_vulkan/vk_texture_cache.h"
#include "video_core/shader_cache.h"

namespace Core {
class System;
}

namespace Shader::IR {
struct Program;
}

namespace VideoCore {
class ShaderNotify;
}

#ifdef PS5_NATIVE
namespace Shader::Ampere {
class NativeMaxwellEnvironment;
class NativeQmdComputeEnvironment;
struct NativeSpirvResult;
}
#include "video_core/renderer_vulkan/native_compute_reuse_cache.h"
#endif
namespace Vulkan {

using Maxwell = Tegra::Engines::Maxwell3D::Regs;

struct ComputePipelineCacheKey {
    u64 unique_hash;
    u32 shared_memory_size;
    std::array<u32, 3> workgroup_size;

    size_t Hash() const noexcept;

    bool operator==(const ComputePipelineCacheKey& rhs) const noexcept;

    bool operator!=(const ComputePipelineCacheKey& rhs) const noexcept {
        return !operator==(rhs);
    }
};
static_assert(std::has_unique_object_representations_v<ComputePipelineCacheKey>);
static_assert(std::is_trivially_copyable_v<ComputePipelineCacheKey>);
static_assert(std::is_trivially_constructible_v<ComputePipelineCacheKey>);

} // namespace Vulkan

namespace std {

template <>
struct hash<Vulkan::ComputePipelineCacheKey> {
    size_t operator()(const Vulkan::ComputePipelineCacheKey& k) const noexcept {
        return k.Hash();
    }
};

} // namespace std

namespace Vulkan {

class ComputePipeline;
class DescriptorPool;
class Device;
#ifdef PS5_NATIVE
class NativeComputeCompileCache;
#endif
class PipelineStatistics;
class RenderPassCache;
class Scheduler;

using VideoCommon::ShaderInfo;

struct ShaderPools {
    void ReleaseContents() {
        flow_block.ReleaseContents();
        block.ReleaseContents();
        inst.ReleaseContents();
    }

    Shader::ObjectPool<Shader::IR::Inst> inst{8192};
    Shader::ObjectPool<Shader::IR::Block> block{32};
    Shader::ObjectPool<Shader::Maxwell::Flow::Block> flow_block{32};
};

class PipelineCache : public VideoCommon::ShaderCache {
public:
    explicit PipelineCache(Tegra::MaxwellDeviceMemoryManager& device_memory_, const Device& device,
                           Scheduler& scheduler, DescriptorPool& descriptor_pool,
                           GuestDescriptorQueue& guest_descriptor_queue,
                           DescriptorBufferRing& descriptor_buffer_ring,
                           RenderPassCache& render_pass_cache, BufferCache& buffer_cache,
                           TextureCache& texture_cache, VideoCore::ShaderNotify& shader_notify_);
    ~PipelineCache();

    [[nodiscard]] GraphicsPipeline* CurrentGraphicsPipeline();
    // Shared 1x/2x/4x/8x/16x selector. The default NS1 path calls this
    // with VK_SAMPLE_COUNT_1_BIT; PS5-native retains authenticated GMMU
    // shader capture and the strict forced-MSAA admission path.
    [[nodiscard]] GraphicsPipeline* CurrentGraphicsPipelineForMsaa(
        VkSampleCountFlagBits requested_samples);

    [[nodiscard]] ComputePipeline* CurrentComputePipeline();

#ifdef PS5_NATIVE
    [[nodiscard]] Shader::Ampere::NativeSpirvResult CompileNativeComputeSpirv(
        Shader::Ampere::NativeMaxwellEnvironment& env,
        u32 qmd_enabled_cbuf_mask = 0xffU) const;
    // Reuse the compiled module when the validated compute environment is
    // unchanged. Only the direct native compute dispatch calls this path.
    [[nodiscard]] Shader::Ampere::NativeSpirvResult CompileNativeComputeSpirvCached(
        Shader::Ampere::NativeMaxwellEnvironment& env,
        Shader::Ampere::NativeQmdComputeEnvironment& qmd_env,
        u32 qmd_enabled_cbuf_mask);
    // Shared GPU timeline owner and bounded native pipeline reuse.
    [[nodiscard]] std::shared_ptr<ComputePipeline> CreateNativeComputePipeline(
        const Shader::Ampere::NativeSpirvResult& shader, u64 shader_hash);
#endif

    void LoadDiskResources(u64 title_id, std::stop_token stop_loading,
                           const VideoCore::DiskResourceLoadCallback& callback);

private:
    [[nodiscard]] GraphicsPipeline* CurrentGraphicsPipelineSlowPath();

    [[nodiscard]] GraphicsPipeline* BuiltPipeline(GraphicsPipeline* pipeline) const noexcept;

    std::unique_ptr<GraphicsPipeline> CreateGraphicsPipeline();

    std::unique_ptr<GraphicsPipeline> CreateGraphicsPipeline(
        ShaderPools& pools, const GraphicsPipelineCacheKey& key,
        std::span<Shader::Environment* const> envs, PipelineStatistics* statistics,
        bool build_in_parallel, bool parallel_translate_stages = false);

    std::unique_ptr<ComputePipeline> CreateComputePipeline(const ComputePipelineCacheKey& key,
                                                           const ShaderInfo* shader);

    std::unique_ptr<ComputePipeline> CreateComputePipeline(ShaderPools& pools,
                                                           const ComputePipelineCacheKey& key,
                                                           Shader::Environment& env,
                                                           PipelineStatistics* statistics,
                                                           bool build_in_parallel);

    void SerializeVulkanPipelineCache(const std::filesystem::path& filename,
                                      const vk::PipelineCache& pipeline_cache, u32 cache_version);

    vk::PipelineCache LoadVulkanPipelineCache(const std::filesystem::path& filename,
                                              u32 expected_cache_version);

    void QueueVulkanPipelineCacheFlush();

    const Device& device;
    Scheduler& scheduler;
    DescriptorPool& descriptor_pool;
    GuestDescriptorQueue& guest_descriptor_queue;
    DescriptorBufferRing& descriptor_buffer_ring;
    RenderPassCache& render_pass_cache;
    BufferCache& buffer_cache;
    TextureCache& texture_cache;
    VideoCore::ShaderNotify& shader_notify;
    bool use_asynchronous_shaders{};
    bool use_vulkan_pipeline_cache{};

    GraphicsPipelineCacheKey graphics_key{};
    GraphicsPipeline* current_pipeline{};

    ::Common::unordered_map<ComputePipelineCacheKey, std::unique_ptr<ComputePipeline>> compute_cache;
#ifdef PS5_NATIVE
    // Authentic Ampere Compute is keyed by process and channel bind epoch
    // plus the complete SPIR-V words, never Maxwell's shader-cache key.
    // Bounded by a byte budget; in-flight dispatches retain shared owners.
    struct NativeComputeReuse {
        const void* process{};
        u64 generation{};
        u64 channel_generation{};
        u64 hash{};
        std::vector<u32> words;
        std::shared_ptr<ComputePipeline> pipeline;
    };
    NativeComputeReuseCache<NativeComputeReuse> native_compute_reuse;
    std::unique_ptr<NativeComputeCompileCache> native_compute_compile_cache;
#endif
#ifdef PS5_NATIVE
    // GPU-owner-only: four fixed positive entries avoid repeatedly hashing
    // alternating compute shaders. The map owns these pipeline objects for
    // this PipelineCache's lifetime. Failed keys are never memoized.
    struct ComputePositive {
        ComputePipelineCacheKey key{};
        ComputePipeline* pipeline{};
    };
    std::array<ComputePositive, 4> recent_compute_pipelines{};
    unsigned next_compute_positive{};
    unsigned preferred_compute_positive{};
#endif
    ::Common::unordered_map<GraphicsPipelineCacheKey, std::unique_ptr<GraphicsPipeline>> graphics_cache;
#ifdef PS5_NATIVE
    // Graphics cache entries with failed shader translation remain null.
    // Allow one delayed recovery per failed key, never a retry per guest draw.
    // Bounded to 64 keys so invalid shaders cannot consume unlimited metadata.
    struct GraphicsRetryState {
        std::chrono::steady_clock::time_point eligible_at{};
        bool attempted{};
    };
    ::Common::unordered_map<GraphicsPipelineCacheKey, GraphicsRetryState> failed_graphics_retries;
    // Independently bounded recovery for failed compute translations.
    struct ComputeRetryState {
        std::chrono::steady_clock::time_point eligible_at{};
        bool attempted{};
    };
    ::Common::unordered_map<ComputePipelineCacheKey, ComputeRetryState> failed_compute_retries;
    // Detailed-only failure receipt cap belongs to this game pipeline-cache
    // generation. A process-global cap masked later FC27 failures and all
    // subsequent titles. Graphics and Compute share this bounded budget.
    std::atomic<unsigned> shader_error_receipts{};
#endif

    ShaderPools main_pools;
#ifdef PS5_NATIVE
    // First-use graphics IR is latency critical and must not wait behind
    // driver-pipeline/prewarm jobs queued on the existing builder pool.
    Common::ThreadWorker shader_translation_workers;
#endif

    Shader::Profile profile;
    Shader::HostTranslateInfo host_info;

    std::filesystem::path pipeline_cache_filename;

    std::filesystem::path vulkan_pipeline_cache_filename;
    vk::PipelineCache vulkan_pipeline_cache;
    size_t pipelines_since_flush{};
    std::chrono::steady_clock::time_point last_flush{};
    std::atomic<size_t> last_cache_size{};
    std::atomic_bool flush_in_flight{};
#ifdef PS5_NATIVE
    // Written by the serializer; consumed only by the GPU-owner thread.
    // Do not mutate pipelines_since_flush concurrently with Vulkan draws.
    std::atomic_bool flush_worker_failed{};
#endif

    Common::ThreadWorker workers;
    Common::ThreadWorker serialization_thread;
    DynamicFeatures dynamic_features;
};

} // namespace Vulkan
