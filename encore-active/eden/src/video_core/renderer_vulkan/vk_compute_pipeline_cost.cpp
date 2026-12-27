// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <array>
#include "common/scope_exit.h"
#include "performance.h"
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include <boost/container/small_vector.hpp>
#include <fmt/format.h>

#ifdef PS5_NATIVE
#include "shader_recompiler/frontend/ampere/native_qmd_compute_environment.h"
#endif
#include "video_core/renderer_vulkan/pipeline_helper.h"
#include "video_core/renderer_vulkan/pipeline_statistics.h"
#include "video_core/renderer_vulkan/vk_buffer_cache.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_descriptor_pool.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_compute_storage_layout.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/shader_handle_program.h"
#include "video_core/shader_notify.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"
#include "video_core/gpu_logging/gpu_logging.h"
#include "common/logging.h"
#include "common/settings.h"

namespace Vulkan {

#ifdef PS5_NATIVE
// Tracks queued and active first-use compute builds, not guest dispatches.
std::atomic<unsigned> pending_first_use_compute_builds{0};
#endif

using Shader::ImageBufferDescriptor;
using Shader::Backend::SPIRV::RESCALING_LAYOUT_WORDS_OFFSET;
using Tegra::Texture::TexturePair;

#ifdef PS5_NATIVE
namespace {
// Per-GPU-thread compute descriptor storage. The lease keeps a nested dispatch
// from corrupting an outer dispatch's views or sampler cursors.
struct ComputeDescriptorScratch {
    boost::container::small_vector<VideoCommon::ImageViewInOut, 64> views;
    boost::container::small_vector<VideoCommon::SamplerId, 64> samplers;
    bool in_use{};
};
thread_local ComputeDescriptorScratch compute_descriptor_scratch;
thread_local ComputeDescriptorScratch compute_descriptor_nested_scratch;

class ComputeDescriptorScratchLease {
public:
    ComputeDescriptorScratchLease() {
        if (!compute_descriptor_scratch.in_use) {
            current = &compute_descriptor_scratch;
            current->in_use = true;
        } else if (!compute_descriptor_nested_scratch.in_use) {
            current = &compute_descriptor_nested_scratch;
            current->in_use = true;
        } else {
            nested = std::make_unique<ComputeDescriptorScratch>();
            current = nested.get();
        }
        current->views.clear();
        current->samplers.clear();
    }
    ~ComputeDescriptorScratchLease() {
        if (!nested) current->in_use = false;
    }
    ComputeDescriptorScratchLease(const ComputeDescriptorScratchLease&) = delete;
    ComputeDescriptorScratchLease& operator=(const ComputeDescriptorScratchLease&) = delete;
    auto& Views() noexcept { return current->views; }
    auto& Samplers() noexcept { return current->samplers; }

private:
    std::unique_ptr<ComputeDescriptorScratch> nested;
    ComputeDescriptorScratch* current{};
};
} // namespace
#endif

ComputePipeline::ComputePipeline(const Device& device_, Scheduler& scheduler, vk::PipelineCache& pipeline_cache_,
                                 DescriptorPool& descriptor_pool,
                                 GuestDescriptorQueue& guest_descriptor_queue_,
                                 DescriptorBufferRing& descriptor_buffer_ring_,
                                 Common::ThreadWorker* thread_worker,
                                 PipelineStatistics* pipeline_statistics,
                                 VideoCore::ShaderNotify* shader_notify, const Shader::Info& info_,
                                 vk::ShaderModule spv_module_, u64 shader_hash_)
    : device{device_},
      pipeline_cache(pipeline_cache_), guest_descriptor_queue{guest_descriptor_queue_},
      descriptor_buffer_ring{descriptor_buffer_ring_}, info{info_},
      shader_hash{shader_hash_}, spv_module(std::move(spv_module_)) {
    if (shader_notify) {
        shader_notify->MarkShaderBuilding();
    }
#ifdef PS5_NATIVE
    // Layout setup and worker queue admission may throw. Return the shader
    // notification unless ownership has passed to the worker or inline build.
    bool build_handed_off = false;
    SCOPE_EXIT {
        if (!build_handed_off && shader_notify) {
            shader_notify->MarkShaderComplete();
        }
    };
#endif
    std::copy_n(info.constant_buffer_used_sizes.begin(), uniform_buffer_sizes.size(),
                uniform_buffer_sizes.begin());
    num_descriptor_entries = NumDescriptorEntries(info);
#ifdef PS5_NATIVE
    // Fixed by the compiled compute shader; safe to read before cache locks.
    num_image_elements = Shader::NumDescriptors(info.texture_buffer_descriptors) +
                         Shader::NumDescriptors(info.image_buffer_descriptors) +
                         Shader::NumDescriptors(info.texture_descriptors) +
                         Shader::NumDescriptors(info.image_descriptors);
    num_textures = Shader::NumDescriptors(info.texture_descriptors);
#endif

    DescriptorLayoutBuilder builder{device};
    builder.Add(info, VK_SHADER_STAGE_COMPUTE_BIT);

    uses_push_descriptor = builder.CanUsePushDescriptor();
    uses_descriptor_buffer = builder.CanUseDescriptorBuffer() && descriptor_buffer_ring.IsValid();
    descriptor_set_layout =
        builder.CreateDescriptorSetLayout(uses_push_descriptor, uses_descriptor_buffer);
    if (uses_descriptor_buffer) {
        descriptor_buffer_layout = builder.MakeDescriptorBufferLayout(*descriptor_set_layout);
        if (!descriptor_buffer_ring.CanAllocate(descriptor_buffer_layout.size)) {
            LOG_DEBUG(Render_Vulkan,
                        "Compute shader {:016X} needs {} descriptor bytes per dispatch, falling "
                        "back to sets",
                        shader_hash, descriptor_buffer_layout.size);
            uses_descriptor_buffer = false;
            descriptor_buffer_layout = {};
            descriptor_set_layout = builder.CreateDescriptorSetLayout(false);
        }
    }
    pipeline_layout = builder.CreatePipelineLayout(*descriptor_set_layout);
    if (!uses_descriptor_buffer) {
        descriptor_update_template =
            builder.CreateTemplate(*descriptor_set_layout, *pipeline_layout, uses_push_descriptor);
        if (!uses_push_descriptor) {
            descriptor_allocator =
                descriptor_pool.Allocator(device, scheduler, *descriptor_set_layout, info);
        }
    }

    auto func{[this, shader_notify, pipeline_statistics
#ifdef PS5_NATIVE
               , counted_first_use = (thread_worker != nullptr)
#endif
               ] {
#ifdef PS5_NATIVE
        // The GPU FIFO may claim RunBuild() while the original shader worker
        // merely observes a claimed task. Keep compute in the priority
        // backlog until the ACTUAL builder finishes or fails.
        SCOPE_EXIT {
            if (counted_first_use)
                pending_first_use_compute_builds.fetch_sub(1, std::memory_order_release);
        };
        ::Eden::Performance::ProbeSchedulerOnce("VkPipelineBuilder");
#endif
        // The Vulkan worker may throw before/after vkCreateComputePipelines;
        // never leave scheduler GPU build_condvar waiters blocked forever.
        SCOPE_EXIT {
            {
                std::scoped_lock lock{build_mutex};
                is_built.store(true, std::memory_order_release);
            }
            build_condvar.notify_all();
            if (shader_notify) {
                shader_notify->MarkShaderComplete();
            }
        };
        try {
        const VkPipelineShaderStageRequiredSubgroupSizeCreateInfoEXT subgroup_size_ci{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO_EXT,
            .pNext = nullptr,
            .requiredSubgroupSize = GuestWarpSize,
        };
        // Force the native guest warp size only when the shader observes lanes.
        // Otherwise the driver's preferred subgroup width can reduce register
        // spills and compile stalls (Eglantine-MKW 5fdcbff).
        const bool uses_warp_ops =
            info.uses_subgroup_vote || info.uses_subgroup_invocation_id ||
            info.uses_subgroup_shuffles || info.uses_subgroup_mask ||
            info.uses_quad_shuffles || info.uses_fswzadd;
        VkPipelineCreateFlags flags{};
        if (device.IsKhrPipelineExecutablePropertiesEnabled() && Settings::values.renderer_debug.GetValue()) {
            flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
        }
        if (uses_descriptor_buffer) {
            flags |= VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;
        }
        const VkComputePipelineCreateInfo compute_ci{
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .pNext = nullptr,
            .flags = flags,
            .stage{
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                .pNext =
                    device.IsExtSubgroupSizeControlSupported() && uses_warp_ops ? &subgroup_size_ci : nullptr,
                .flags = 0,
                .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                .module = *spv_module,
                .pName = "main",
                .pSpecializationInfo = nullptr,
            },
            .layout = *pipeline_layout,
            .basePipelineHandle = 0,
            .basePipelineIndex = 0,
        };
            pipeline = device.GetLogical().CreateComputePipeline(compute_ci, *pipeline_cache);
        // Log compute pipeline creation
        if (GPU::Logging::IsActive()) {
            GPU::Logging::GPULogger::GetInstance().LogPipelineStateChange(
                "ComputePipeline created"
            );
        }

        if (pipeline_statistics && pipeline) {
            pipeline_statistics->Collect(device, *pipeline);
        }
        } catch (const std::exception& exception) {
            LOG_CRITICAL(Render_Vulkan, "Compute pipeline build failed {:016X}: {}",
                         shader_hash, exception.what());
        } catch (...) {
            LOG_CRITICAL(Render_Vulkan, "Compute pipeline build failed {:016X}: unknown exception",
                         shader_hash);
        }
    }};
    build_task = std::move(func);
    if (thread_worker) {
#ifdef PS5_NATIVE
        pending_first_use_compute_builds.fetch_add(1, std::memory_order_release);
        try {
            thread_worker->QueueWork([this, lease = build_queue_lifetime] {
                std::scoped_lock lock{lease->mutex};
                // The GPU FIFO may have built the compute pipeline and
                // freed its owner while this shader-work ticket was queued.
                if (lease->destroyed) return;
                RunBuild();
            });
        } catch (...) {
            pending_first_use_compute_builds.fetch_sub(1, std::memory_order_release);
            throw;
        }
        build_handed_off = true;
#else
        thread_worker->QueueWork([this] { RunBuild(); });
#endif
    } else {
#ifdef PS5_NATIVE
        build_handed_off = true;
#endif
        RunBuild();
    }
}

ComputePipeline::~ComputePipeline() {
    // All backends can have a queued asynchronous Vulkan builder. Join its
    // publication before destroying shader modules and pipeline layouts.
    // The native path additionally needs to retire a stale worker ticket.
    // Unlike inline pipelines, the native queued first-use path can still
    // have an unclaimed worker callback when the cache evicts this object.
    // Wait for its actual Vulkan builder, then close the worker lease.
    if (!is_built.load(std::memory_order_acquire)) {
        std::unique_lock lock{build_mutex};
        build_condvar.wait(lock, [this] {
            return is_built.load(std::memory_order_acquire);
        });
    }
#ifdef PS5_NATIVE
    {
        std::scoped_lock lock{build_queue_lifetime->mutex};
        build_queue_lifetime->destroyed = true;
    }
#endif
}

void ComputePipeline::RunBuild() {
    if (build_claimed.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    // The build callback publishes is_built before it returns. Cache teardown
    // may then destroy this pipeline; never access its members afterward.
    // Transfer ownership while this instance is still guaranteed alive.
    auto task = std::move(build_task);
    build_task = nullptr;
    task();
}

#ifdef PS5_NATIVE
void ComputePipeline::PreflightDescriptorScratch() {
    // Reserve on the GPU owner, before the paired guest cache mutexes.
    // Compare guest payload bytes only after their normal synchronization.
    if (uses_descriptor_buffer &&
        last_descriptor_payload.capacity() < num_descriptor_entries) {
        last_descriptor_payload.reserve(num_descriptor_entries);
    }
    // No guest texture/cache data is consulted here: counts are immutable.
    // Skip the slot currently owned by a nested Configure invocation.
    auto& scratch = compute_descriptor_scratch.in_use
                        ? compute_descriptor_nested_scratch
                        : compute_descriptor_scratch;
    if (scratch.in_use) return;
    if (scratch.views.capacity() < num_image_elements)
        scratch.views.reserve(num_image_elements);
    if (scratch.samplers.capacity() < num_textures)
        scratch.samplers.reserve(num_textures);
}
#endif

bool ComputePipeline::Configure(Tegra::Engines::KeplerCompute& kepler_compute,
                                Tegra::MemoryManager& gpu_memory, Scheduler& scheduler,
                                BufferCache& buffer_cache, TextureCache& texture_cache) {
    // Same reflection walker as native Ampere: validate the flattened SSBO
    // layout *before* changing any guest descriptor state. Maxwell's one-
    // element descriptors preserve the exact existing binding and order.
    // Match the common BufferCache capacity, not a second hard-coded limit.
    const u32 max_storage_slots = num_descriptor_entries > VideoCommon::NUM_STORAGE_BUFFERS
        ? VideoCommon::NUM_STORAGE_BUFFERS : static_cast<u32>(num_descriptor_entries);
    const auto valid_storage_layout = ComputeStorageLayout::ForEach(
        info.storage_buffers_descriptors,
        max_storage_slots,
        [](u32, u32, u32, bool) { return true; });
    if (!valid_storage_layout) return false;
    // QMD and shader reflection both originate in guest input. A release
    // ASSERT does not protect the const-buffer array or a variable bit shift
    // in the actual texture/image handle reader. Validate each descriptor
    // BEFORE reserving queue slots or binding any writable guest resources.
    const auto& qmd{kepler_compute.launch_description};
    const auto& cbufs{qmd.const_buffer_config};
    // Shader reflection describes a whole handle array, not proof that its
    // guest CBUF words are mapped. Check the exact first-through-last span
    // before issuing any 32-bit GMMU read or publishing a descriptor.
    const auto mapped_handle_span = [&](u32 bank, u32 first, u64 last_word) {
        const auto& cbuf = cbufs[bank];
        if (last_word < first ||
            last_word > u64{~u32{0}} - (sizeof(u32) - 1) ||
            last_word + sizeof(u32) > cbuf.size) {
            return false;
        }
        const GPUVAddr base = cbuf.Address();
        if (base > (std::numeric_limits<GPUVAddr>::max)() -
                       (last_word + sizeof(u32))) {
            return false;
        }
        const GPUVAddr begin = base + first;
        const u64 bytes = last_word + sizeof(u32) - first;
        return gpu_memory.IsGranularRange(begin, bytes) ||
               gpu_memory.IsFullyMappedRange(begin, bytes);
    };
    const auto valid_handles{[&](const auto& descriptors) {
        for (const auto& desc : descriptors) {
            if (desc.count == 0) continue;
            if (desc.handle_program != ~0U) {
                if (desc.count != 1 || desc.handle_program >= info.handle_programs.size()) {
                    return false;
                }
                continue;
            }
            if (desc.cbuf_index == Shader::IMMEDIATE_HANDLE_CBUF_INDEX) {
                if (desc.count != 1) return false;
                continue;
            }
            // Native Ampere QMD3 uses ConfigureNative with its own owner;
            // this Kepler path has no graphics attribute-handle register.
            if (desc.cbuf_index >= cbufs.size() || desc.size_shift >= 32 ||
                ((qmd.const_buffer_enable_mask >> desc.cbuf_index) & 1U) == 0) {
                return false;
            }
            if (desc.has_secondary &&
                (desc.secondary_cbuf_index >= cbufs.size() ||
                 ((qmd.const_buffer_enable_mask >> desc.secondary_cbuf_index) & 1U) == 0)) {
                return false;
            }
            // The Kepler handle walker uses a u32 index shift/CBUF sum.
            // Check the final element before publishing any descriptor
            // queue entries, including dynamically indexed secondary words.
            const u64 last_index_offset = u64{desc.count - 1} << desc.size_shift;
            if (last_index_offset > u64{~u32{0}} - desc.cbuf_offset ||
                (desc.has_secondary && desc.secondary_is_dynamic &&
                 last_index_offset > u64{~u32{0}} - desc.secondary_cbuf_offset)) {
                return false;
            }
            if (!mapped_handle_span(desc.cbuf_index, desc.cbuf_offset,
                                    u64{desc.cbuf_offset} + last_index_offset) ||
                (desc.has_secondary &&
                 !mapped_handle_span(desc.secondary_cbuf_index,
                                     desc.secondary_cbuf_offset,
                                     u64{desc.secondary_cbuf_offset} +
                                         (desc.secondary_is_dynamic ? last_index_offset : 0)))) {
                return false;
            }
        }
        return true;
    }};
    if (!valid_handles(info.texture_buffer_descriptors) ||
        !valid_handles(info.image_buffer_descriptors) ||
        !valid_handles(info.texture_descriptors) ||
        !valid_handles(info.image_descriptors)) {
        return false;
    }
    // A descriptor-free compute shader must not reserve the legacy 1024
    // guest entries or wait for a GPU worker while holding both cache locks.
    if (num_descriptor_entries == 0) {
        guest_descriptor_queue.AcquireKnownEmpty(uses_descriptor_buffer);
    } else {
        guest_descriptor_queue.Acquire(scheduler, num_descriptor_entries, uses_descriptor_buffer);
    }

    buffer_cache.SetComputeUniformBufferState(info.constant_buffer_mask, &uniform_buffer_sizes);
    buffer_cache.UnbindComputeStorageBuffers();
    // Reflected descriptor arrays are a sequence of 16-byte CBUF records.
    // This shared walker handles 1-element NS1 descriptors unchanged and
    // also admits valid arrays; no Kepler/Ampere decoding is performed here.
    const bool bound_storage = ComputeStorageLayout::ForEach(
        info.storage_buffers_descriptors,
        max_storage_slots,
        [&](u32 index, u32 bank, u32 offset, bool writable) {
            buffer_cache.BindComputeStorageBuffer(index, bank, offset, writable);
            return true;
        });
    if (!bound_storage) return false;

    // No TIC/TSC state is consumed by a shader that has no sampled,
    // storage or texel-buffer images. Defer table synchronization until a
    // later compute pipeline actually uses descriptor tables.
    if (!info.texture_buffer_descriptors.empty() ||
        !info.image_buffer_descriptors.empty() ||
        !info.texture_descriptors.empty() ||
        !info.image_descriptors.empty()) {
        texture_cache.SynchronizeDescriptors(true);
    }

#ifdef PS5_NATIVE
    // Preallocated by DispatchCompute before its paired cache mutexes.
    // A nested call leases another slot rather than overwriting these IDs.
    ComputeDescriptorScratchLease scratch;
    auto& views = scratch.Views();
    auto& samplers = scratch.Samplers();
    views.reserve(num_image_elements);
    samplers.reserve(num_textures);
#else
    boost::container::small_vector<VideoCommon::ImageViewInOut, 64> views;
    boost::container::small_vector<VideoCommon::SamplerId, 64> samplers;
#endif

    const bool via_header_index{qmd.linked_tsc != 0};
#ifdef PS5_NATIVE
    // Descriptor synchronization above fixes the TSC table for this dispatch.
    // This dispatch-local memo preserves all 16 distinct sampler handles
    // even when their low bits collide. No heap allocation or cross-dispatch
    // reuse; an overflowing table resolves the handle normally.
    struct ComputeSamplerMemo {
        u32 handle;
        VideoCommon::SamplerId id;
    };
    // Only a 16-bit occupancy mask needs zeroing for each compute dispatch.
    // Cold entries are never read until their handle/id have both been set.
    std::array<ComputeSamplerMemo, 16> sampler_memo;
    u32 occupied_sampler_slots{};
    const auto resolve_sampler{[&](u32 handle) -> VideoCommon::SamplerId {
        const std::size_t first = (handle ^ (handle >> 4)) & 15U;
        for (std::size_t offset = 0; offset < sampler_memo.size(); ++offset) {
            const std::size_t slot = (first + offset) & 15U;
            const u32 bit = u32{1} << slot;
            auto& entry = sampler_memo[slot];
            if (occupied_sampler_slots & bit) {
                if (entry.handle == handle) return entry.id;
                continue;
            }
            entry.id = texture_cache.GetSamplerId(handle, true);
            entry.handle = handle;
            occupied_sampler_slots |= bit;
            return entry.id;
        }
        return texture_cache.GetSamplerId(handle, true);
    }};
#endif
    const auto cbuf_binding{[&](u32 cbuf) -> VideoCommon::CbufBinding {
        if (cbuf >= cbufs.size() || ((qmd.const_buffer_enable_mask >> cbuf) & 1U) == 0) {
            return {};
        }
        return {cbufs[cbuf].Address(), static_cast<u32>(cbufs[cbuf].size)};
    }};
    bool handle_program_rejected{};
    const auto read_handle{[&](const auto& desc, u32 index) {
        if (desc.handle_program != ~0U) {
            // Handle computed from the live constant and storage buffer words.
            const u32 raw = VideoCommon::EvaluateTextureHandle(
                info, desc.handle_program, gpu_memory, cbuf_binding,
                device.GetStorageBufferAlignment(), index);
            if (!VideoCommon::ValidateHandleProgramTexture(
                    texture_cache, desc, raw, via_header_index, true))
                handle_program_rejected = true;
            return TexturePair(raw, via_header_index);
        }
        if (desc.cbuf_index == Shader::IMMEDIATE_HANDLE_CBUF_INDEX) {
            ASSERT(desc.count == 1);
            return TexturePair(desc.cbuf_offset, via_header_index);
        }
        ASSERT(((qmd.const_buffer_enable_mask >> desc.cbuf_index) & 1) != 0);
        const u32 index_offset{index << desc.size_shift};
        const u32 offset{desc.cbuf_offset + index_offset};
        const GPUVAddr addr{cbufs[desc.cbuf_index].Address() + offset};
        if constexpr (std::is_same_v<decltype(desc), const Shader::TextureDescriptor&> ||
                      std::is_same_v<decltype(desc), const Shader::TextureBufferDescriptor&> ||
                      std::is_same_v<decltype(desc), const Shader::ImageDescriptor&> ||
                      std::is_same_v<decltype(desc), const Shader::ImageBufferDescriptor&>) {
            if (desc.has_secondary) {
                ASSERT(((qmd.const_buffer_enable_mask >> desc.secondary_cbuf_index) & 1) != 0);
                const u32 secondary_offset{Shader::SecondaryTextureHandleOffset(desc, index_offset)};
                const GPUVAddr separate_addr{cbufs[desc.secondary_cbuf_index].Address() +
                                             secondary_offset};
                const u32 lhs_raw = Shader::TransformTextureHandleWord(
                        gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left);
                const u32 rhs_raw = Shader::TransformTextureHandleWord(
                        gpu_memory.Read<u32>(separate_addr), desc.secondary_mask, desc.secondary_shift_left);
                return TexturePair(lhs_raw | rhs_raw | desc.literal_bits, via_header_index);
            }
        }
        return TexturePair(Shader::TransformTextureHandleWord(
            gpu_memory.Read<u32>(addr), desc.primary_mask, desc.shift_left) | desc.literal_bits, via_header_index);
    }};
    const auto add_image{[&](const auto& desc, bool blacklist) {
        for (u32 index = 0; index < desc.count; ++index) {
            const auto handle{read_handle(desc, index)};
            views.push_back({
                .index = handle.first,
                .blacklist = blacklist,
                .id = {},
            });
        }
    }};
    for (const auto& desc : info.texture_buffer_descriptors) {
        add_image(desc, false);
    }
    for (const auto& desc : info.image_buffer_descriptors) {
        add_image(desc, false);
    }
    for (const auto& desc : info.texture_descriptors) {
        for (u32 index = 0; index < desc.count; ++index) {
            const auto handle{read_handle(desc, index)};
            views.push_back({handle.first});

#ifdef PS5_NATIVE
            samplers.push_back(resolve_sampler(handle.second));
#else
            VideoCommon::SamplerId sampler = texture_cache.GetSamplerId(handle.second, true);
            samplers.push_back(sampler);
#endif
        }
    }
    for (const auto& desc : info.image_descriptors) {
        add_image(desc, desc.is_written);
    }
    if (handle_program_rejected) {
        return false;
    }
    texture_cache.FillImageViews(std::span(views.data(), views.size()), true);

    buffer_cache.UnbindComputeTextureBuffers();
    size_t index{};
    const auto add_buffer{[&](const auto& desc) {
        constexpr bool is_image = std::is_same_v<decltype(desc), const ImageBufferDescriptor&>;
        for (u32 i = 0; i < desc.count; ++i) {
            bool is_written{false};
            if constexpr (is_image) {
                is_written = desc.is_written;
            }
            ImageView& image_view = texture_cache.GetImageView(views[index].id);
            PixelFormat format{image_view.format};
            if constexpr (is_image) {
                if (const auto explicit_format{PixelFormatFromImageFormat(desc.format)}) {
                    format = *explicit_format;
                }
            }
            buffer_cache.BindComputeTextureBuffer(index, image_view.GpuAddr(),
                                                  image_view.BufferSize(), format,
                                                  is_written, is_image);
            ++index;
        }
    }};
    std::ranges::for_each(info.texture_buffer_descriptors, add_buffer);
    std::ranges::for_each(info.image_buffer_descriptors, add_buffer);

    if (!buffer_cache.UpdateComputeBuffers()) {
        return false;
    }
    buffer_cache.BindHostComputeBuffers();
    if (buffer_cache.any_buffer_uploaded) {
        buffer_cache.runtime.PostCopyBarrier();
        buffer_cache.any_buffer_uploaded = false;
    }
    if (buffer_cache.HasBufferAdmissionFailure()) return false;

    RescalingPushConstant rescaling;
    const VideoCommon::SamplerId* samplers_it{samplers.data()};
    const VideoCommon::ImageViewInOut* views_it{views.data()};
    PushImageDescriptors(texture_cache, guest_descriptor_queue, info, rescaling, samplers_it,
                         views_it);

    if (guest_descriptor_queue.UpdateCount() != num_descriptor_entries) {
        LOG_CRITICAL(Render_Vulkan, "Compute descriptor count mismatch: expected {}, got {}",
                     num_descriptor_entries, guest_descriptor_queue.UpdateCount());
        return false;
    }

    // Match the builder's release publication before using its pipeline handle.
    // A ready fast path skips the queued wait, so relaxed is insufficient here.
    if (!is_built.load(std::memory_order_acquire)) {
#ifdef PS5_NATIVE
        // The Vulkan worker processes command chunks in FIFO order. Once a
        // readiness wait precedes the first draw, later draws for this same
        // pipeline are already ordered behind it. GPU-owner thread only.
        if (!first_use_wait_recorded) {
#endif
        // Wait for the pipeline to be built
        scheduler.Record([this](vk::CommandBuffer) {
            RunBuild();
            // Builder published the pipeline before this ordered GPU callback.
            // Acquire its completion without taking a redundant build mutex.
            // An unfinished build still follows the original condition wait.
            if (is_built.load(std::memory_order_acquire)) return;
#ifdef PS5_NATIVE
            // Publication can race the initial fast acquire. The build owner
            // holds this mutex when publishing, so a false result here means
            // the condition wait must actually release the lock.
            // Include contention acquiring build_mutex in the keyed
            // diagnostic; a genuinely blocked condvar wait must not omit
            // the GPU worker's preceding mutex delay.
            ::Eden::Performance::PipelineWaitTrace keyed_wait;
            std::unique_lock lock{build_mutex};
            keyed_wait.MarkLockAcquired();
            if (is_built.load(std::memory_order_acquire)) {
                lock.unlock();
                // A publisher may complete while this GPU callback waits
                // for build_mutex. Do not call condvar; report only genuine
                // (>1ms) mutex contention, never an instant ready callback.
                if (keyed_wait.WasBlockedOnMutex())
                    keyed_wait.Complete("compute", diagnostic_cache_key_hash, IsBound());
                return;
            }
#endif
            auto timer = Eden::Performance::VulkanTimer(16);
            // Only unfinished builds contribute a worker wait; no clock in quiet mode.
            ::Eden::Performance::CachePhaseTimer pipeline_ready_wait{
                ::Eden::Performance::CachePhase::ComputePipelineWait,
                ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)};
#ifndef PS5_NATIVE
            std::unique_lock lock{build_mutex};
#endif
            build_condvar.wait(lock, [this] { return is_built.load(std::memory_order::relaxed); });
#ifdef PS5_NATIVE
            lock.unlock();
            pipeline_ready_wait.Stop();
            timer.reset(); // Exclude diagnostic print I/O from VulkanTimer(16).
            keyed_wait.Complete("compute", diagnostic_cache_key_hash, IsBound());
#endif
        });
#ifdef PS5_NATIVE
        first_use_wait_recorded = true;
        }
#endif
    }

    // Log compute pipeline binding
    if (GPU::Logging::IsActive() &&
        Settings::values.gpu_log_vulkan_calls.GetValue()) {
        GPU::Logging::GPULogger::GetInstance().LogPipelineBind(true, "compute pipeline");
    }

    const DescriptorUpdateEntry* const descriptor_data{guest_descriptor_queue.UpdateData()};
    VkDeviceSize descriptor_buffer_offset{};
    u32 descriptor_buffer_chunk{};
    if (uses_descriptor_buffer) {
#ifdef PS5_NATIVE
        // Same payload and generation: keep the previously uploaded bytes,
        // extending the GPU ring tick without another allocation or upload.
        const bool reuse_allocation =
            last_descriptor_buffer_valid &&
            last_descriptor_buffer_generation == descriptor_buffer_ring.CurrentGeneration() &&
            last_descriptor_payload.size() == num_descriptor_entries &&
            (num_descriptor_entries == 0 ||
             std::memcmp(last_descriptor_payload.data(), descriptor_data,
                         num_descriptor_entries * sizeof(DescriptorUpdateEntry)) == 0);
        if (reuse_allocation) {
            descriptor_buffer_offset = last_descriptor_buffer_offset;
            descriptor_buffer_chunk = last_descriptor_buffer_chunk;
            descriptor_buffer_ring.TouchFrame(scheduler);
        } else
#endif
        {
            const DescriptorBufferRing::Allocation alloc{
                descriptor_buffer_ring.Allocate(scheduler, descriptor_buffer_layout.size)};
            if (!alloc.host) {
                LOG_DEBUG(Render_Vulkan, "Failed to reserve descriptor memory, skipping dispatch");
                return false;
            }
            WriteDescriptorBuffer(device, descriptor_buffer_layout, descriptor_data, alloc.host);
            descriptor_buffer_offset = alloc.offset;
            descriptor_buffer_chunk = alloc.chunk;
#ifdef PS5_NATIVE
            last_descriptor_buffer_offset = alloc.offset;
            last_descriptor_buffer_chunk = alloc.chunk;
            last_descriptor_buffer_generation = alloc.generation;
            if (num_descriptor_entries != 0) {
                last_descriptor_payload.assign(descriptor_data,
                                               descriptor_data + num_descriptor_entries);
            } else {
                last_descriptor_payload.clear();
            }
            last_descriptor_buffer_valid = true;
#endif
        }
    }

    const bool bind_descriptor_buffer{
        uses_descriptor_buffer && scheduler.UpdateDescriptorBufferChunk(descriptor_buffer_chunk)};

    const bool is_rescaling = !info.texture_descriptors.empty() || !info.image_descriptors.empty();
    scheduler.Record([this, descriptor_data, is_rescaling, descriptor_buffer_offset,
                      descriptor_buffer_chunk, bind_descriptor_buffer,
                      rescaling_data = rescaling.Data()](vk::CommandBuffer cmdbuf) {
        if (bind_descriptor_buffer) {
            const VkDescriptorBufferBindingInfoEXT binding_info{
                descriptor_buffer_ring.BindingInfo(descriptor_buffer_chunk)};
            cmdbuf.BindDescriptorBuffersEXT(binding_info);
        }
        if (!pipeline) {
            return;
        }
        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);
        if (!descriptor_set_layout) {
            return;
        }
        if (is_rescaling) {
            cmdbuf.PushConstants(*pipeline_layout, VK_SHADER_STAGE_COMPUTE_BIT,
                                 RESCALING_LAYOUT_WORDS_OFFSET, sizeof(rescaling_data),
                                 rescaling_data.data());
        }
        if (uses_descriptor_buffer) {
            const u32 buffer_index{};
            cmdbuf.SetDescriptorBufferOffsetsEXT(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline_layout,
                                                 0, buffer_index, descriptor_buffer_offset);
        } else if (uses_push_descriptor) {
            cmdbuf.PushDescriptorSetWithTemplateKHR(*descriptor_update_template, *pipeline_layout,
                                                    0, descriptor_data);
        } else {
            const VkDescriptorSet descriptor_set{descriptor_allocator.Commit()};
            const vk::Device& dev{device.GetLogical()};
            dev.UpdateDescriptorSet(descriptor_set, *descriptor_update_template, descriptor_data);
            cmdbuf.BindDescriptorSets(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline_layout, 0,
                                      descriptor_set, nullptr);
        }
    });
    return true;
}

#ifdef PS5_NATIVE
// Native QMD3 buffer-only Vulkan descriptor path. The caller owns the GPU
// channel lock and must revalidate its native engine ticket before dispatch.
// The legacy KeplerCompute::launch_description is never read here.
bool ComputePipeline::ConfigureNative(
    const Shader::Ampere::NativeQmdResourcePlan& resources,
    Tegra::MemoryManager& gpu_memory, Scheduler& scheduler,
    BufferCache& buffer_cache,
    std::span<const NativeComputeImageBinding> images,
    std::span<const NativeComputeTexelBinding> texels,
    std::vector<NativeComputeBufferBinding>& buffer_bindings,
    Shader::Ampere::NativeQmdContiguousSpanCache* span_cache) {
    static std::atomic<u32> configure_rejects{};
    const auto configure_reject = [](const char* reason) {
        const u32 n = configure_rejects.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 16 || (n & (n - 1)) == 0) {
            std::fprintf(stderr,
                         "EDEN_NS2_COMPUTE_CONFIGURE_REJECT count=%u reason=%s\n",
                         n, reason);
            std::fflush(stderr);
        }
        return false;
    };
    buffer_bindings.clear();
    // Exactly the shared NS1 descriptor layout: CBUF, SSBO, sampled texel,
    // storage texel, sampled image, storage image. Native QMD3 owns guest
    // addresses and the GPU fence; BufferCache owns VkBuffer/VkBufferView.
    const size_t sampled = Shader::NumDescriptors(info.texture_descriptors);
    const size_t storage = Shader::NumDescriptors(info.image_descriptors);
    const size_t sampled_texel = Shader::NumDescriptors(info.texture_buffer_descriptors);
    const size_t storage_texel = Shader::NumDescriptors(info.image_buffer_descriptors);
    const bool with_images = !images.empty() || !texels.empty();
    if (!resources.HasResolvedGpuBufferBindings() ||
        resources.requires_tic_tsc != with_images ||
        texels.size() != sampled_texel + storage_texel ||
        images.size() != sampled + storage ||
        resources.uniform_buffers.size() + resources.storage_buffers.size() +
            images.size() + texels.size() != num_descriptor_entries)
        return configure_reject("layout");
    // Shared SPIR-V global load/store masks NVN SSBO addresses to this
    // physical device's alignment. Reject a native QMD record whose
    // BufferCache base would differ from the address seen in the shader.
    // This also checks the 1:1 reflected NVN-used slot layout and rejects
    // missing/unknown-size backing. NS1 Configure is untouched.
    if (resources.uses_global_memory &&
        (!device.IsShaderInt64Supported() ||
         !Shader::Ampere::NativeQmdGlobalMemoryLayoutMatches(
             info, resources, device.GetStorageBufferAlignment())))
        return configure_reject("global_layout");
    for (size_t i = 0; i < images.size(); ++i) {
        const auto& image = images[i];
        const bool expected_storage = i >= sampled;
        if (image.null_image) {
            if (image.storage != expected_storage ||
                image.cache_view != VideoCommon::NULL_IMAGE_VIEW_ID ||
                image.image_pin || image.view_pin ||
                image.guest_gpu_address || image.guest_cpu_address ||
                image.guest_bytes ||
                (expected_storage ? (image.sampler != VK_NULL_HANDLE || image.sampler_pin)
                                  : (!image.sampler || image.sampler_pin)))
                return configure_reject("null_image_binding");
            continue;
        }
        if (!image.view || !image.image_pin || !image.view_pin ||
            !image.guest_gpu_address || !image.guest_bytes ||
            image.storage != expected_storage ||
            (!expected_storage && (!image.sampler || !image.sampler_pin)) ||
            (expected_storage && image.sampler != VK_NULL_HANDLE))
            return configure_reject("image_binding");
    }
    // Refuse a mismatched TIC-backed texel span before allocating a Vulkan
    // descriptor. Only buffer-mode TIC views can arrive through this path.
    for (size_t i = 0; i < texels.size(); ++i) {
        const auto& texel = texels[i];
        if (!texel.guest_gpu_address || !texel.guest_bytes ||
            texel.format == VideoCore::Surface::PixelFormat::Invalid ||
            texel.storage != (i >= sampled_texel))
            return configure_reject("texel_binding");
    }
    // Never bind the wrong bank. Layout order is fixed by the compiled SPIR-V
    // descriptor vectors; QMD CBUF bank indices are not contiguous in general.
    size_t uniform_pos{};
    for (const auto& entry : info.constant_buffer_descriptors) {
        for (u32 n = 0; n < entry.count; ++n) {
            if (uniform_pos >= resources.uniform_buffers.size() ||
                resources.uniform_buffers[uniform_pos++].qmd_index != entry.index + n)
                return configure_reject("uniform_layout");
        }
    }
    if (uniform_pos != resources.uniform_buffers.size())
        return configure_reject("uniform_count");
    // Match the same flattened SPIR-V layout used by Switch 1. Native GPU
    // VA mapping/epoch safety still belongs to its QMD3 owner below.
    size_t storage_count{};
    const bool native_layout_valid = ComputeStorageLayout::ForEach(
        info.storage_buffers_descriptors,
        static_cast<u32>(resources.storage_buffers.size()),
        [&](u32 index, u32, u32, bool writable) {
            ++storage_count;
            return resources.storage_buffers[index].is_written == writable;
        });
    if (!native_layout_valid || storage_count != resources.storage_buffers.size() ||
        storage_count > device.GetMaxPerStageDescriptorStorageBuffers() ||
        storage_count > device.GetMaxDescriptorSetStorageBuffers())
        return configure_reject("storage_layout");
    for (const auto& buffer : resources.storage_buffers) {
        if (buffer.bytes > device.GetMaxStorageBufferRange())
            return configure_reject("storage_range");
    }

    // CBUF/SSBO and TIC images share ONE 49-bit GMMU admission policy.
    // Only physically contiguous full spans are admitted; sparse mappings
    // must be handled by their dedicated residency owner, never guessed.
    const auto mapped = [&](u64 addr, u32 bytes, u64* cpu_out = nullptr) {
        const auto map = [&](u64 page) {
            return gpu_memory.GpuToCpuAddress(page);
        };
        if (span_cache)
            return span_cache->Validate(addr, bytes, map, cpu_out);
        if (cpu_out)
            return Shader::Ampere::NativeQmdContiguousGpuSpanAddress(
                addr, bytes, map, cpu_out);
        return Shader::Ampere::NativeQmdContiguousGpuSpan(addr, bytes, map);
    };
    if (!resources.ValidateGpuBufferMappings(mapped))
        return configure_reject("buffer_mappings");
    for (const auto& texel : texels) {
        u64 cpu{};
        if (!mapped(texel.guest_gpu_address, texel.guest_bytes, &cpu) ||
            cpu != texel.guest_cpu_address)
            return configure_reject("texel_mapping");
    }

    // Avoid declaring a pending asynchronous pipeline successful. Unlike the
    // NS1 path, this experimental path fails closed if driver creation failed.
    {
        std::unique_lock lock{build_mutex};
        build_condvar.wait(lock, [this] {
            return is_built.load(std::memory_order_acquire);
        });
        // A successful native QMD3 dispatch must have both the Vulkan
        // pipeline layout and every required descriptor-set layout. The
        // recorded lambda would otherwise silently skip descriptor binding
        // while the renderer could still mark guest SSBOs as GPU-written.
        // Empty shaders are allowed to omit a descriptor-set layout.
        if (!pipeline || !pipeline_layout ||
            (num_descriptor_entries && !descriptor_set_layout))
            return configure_reject("pipeline_missing");
    }

    using BoundBuffer = NativeComputeBufferBinding;
    std::vector<BoundBuffer> staged;
    std::vector<BoundBuffer> staged_texels;
    staged.reserve(resources.uniform_buffers.size() + resources.storage_buffers.size());
    staged_texels.reserve(texels.size());
    const auto resolve = [&](u64 address, u32 size, bool written,
                             std::vector<BoundBuffer>& output) {
        if (address == 0 && size == 0) {
            // A clean null SSBO descriptor proven guarded-only by the
            // compiler: never resolve guest memory. The emitted live-size
            // guard skips every access. Devices with nullDescriptor bind the
            // shared null descriptor; PS5 RADV lacks VK_EXT_robustness2, so
            // bind a real zero-filled substitute with STORAGE_BUFFER usage.
            output.push_back({});
            auto& null_binding = output.back();
            null_binding.is_written = written;
            null_binding.null_buffer = true;
            if (!device.HasNullDescriptor()) {
                null_binding.handle = buffer_cache.runtime.NullStorageBuffer();
                if (null_binding.handle == VK_NULL_HANDLE) {
                    return configure_reject("null_storage_substitute");
                }
                null_binding.address = device.IsBufferDeviceAddressSupported()
                    ? device.GetLogical().GetBufferDeviceAddress(null_binding.handle)
                    : 0;
                null_binding.offset = 0;
                null_binding.bytes = FALLBACK_BUFFER_SIZE;
                if (uses_descriptor_buffer && null_binding.address == 0) {
                    return configure_reject("null_storage_substitute");
                }
            }
            return true;
        }
        u64 mapped_cpu{};
        const auto cpu = gpu_memory.GpuToCpuAddress(address);
        if (!cpu || !mapped(address, size, &mapped_cpu) || *cpu != mapped_cpu) {
            return configure_reject("resolve_mapping");
        }
        auto [buffer, offset] = buffer_cache.ObtainBuffer(
            address, size, VideoCommon::ObtainBufferSynchronize::FullSynchronize,
            VideoCommon::ObtainBufferOperation::DoNothing);
        if (!buffer || buffer->IsFallback() || buffer->Handle() == VK_NULL_HANDLE ||
            size == 0 || !buffer->IsInBounds(*cpu, size) ||
            offset != *cpu - buffer->CpuAddr() ||
            (uses_descriptor_buffer && buffer->DeviceAddress() == 0)) {
            return configure_reject("resolve_obtain");
        }
        buffer->MarkUsage(offset, size);
        output.push_back({buffer->Handle(), buffer->DeviceAddress(),
                          offset, size, address, *cpu, written});
        return true;
    };
    bool ready = false;
    // A later CBUF, SSBO or TIC-backed buffer may merge the owner acquired
    // earlier in this same dispatch. Resolve ALL of them in one transaction
    // and repeat the complete plan after any cache deletion. Store handles,
    // never pointers into SlotVector (its storage may also relocate on insert).
    buffer_cache.BufferOperations([&] {
        staged.clear();
        staged_texels.clear();
        ready = resources.StageVulkanBufferBindings(
            mapped,
            [&](u32, u32, u64 address, u32 size) {
                return resolve(address, size, false, staged);
            },
            [&](u32, u64 address, u32 size, bool written) {
                return resolve(address, size, written, staged);
            },
            [&] { staged.clear(); }, with_images);
        if (!ready) {
            return;
        }
        for (const auto& texel : texels) {
            u64 cpu{};
            if (!mapped(texel.guest_gpu_address, texel.guest_bytes, &cpu) ||
                cpu != texel.guest_cpu_address ||
                !resolve(texel.guest_gpu_address, texel.guest_bytes, texel.is_written, staged_texels) ||
                staged_texels.back().offset > u64{~u32{0}}) {
                ready = false;
                return;
            }
        }
    });
    if (!ready || staged.size() !=
                      num_descriptor_entries - images.size() - texels.size() ||
        staged_texels.size() != texels.size()) {
        return configure_reject("staging");
    }
    // Reauthenticate the actual final owner, not merely GMMU continuity.
    // No new buffer acquisition or descriptor allocation can repair a stale
    // staged handle after publication. This lookup is strictly non-allocating.
    const auto stable_owner = [&](const BoundBuffer& item) -> Buffer* {
        const auto physical = gpu_memory.GpuToCpuAddress(item.gpu);
        u64 mapped_cpu{};
        if (!physical || *physical != item.physical ||
            !mapped(item.gpu, item.bytes, &mapped_cpu) ||
            mapped_cpu != item.physical) {
            return nullptr;
        }
        const auto [buffer, offset] = buffer_cache.LookupCPUBuffer(*physical, item.bytes);
        if (!buffer || buffer->IsFallback() || buffer->Handle() != item.handle ||
            buffer->DeviceAddress() != item.address || offset != item.offset) {
            return nullptr;
        }
        return buffer;
    };
    if (!resources.ValidateGpuBufferMappings(mapped)) {
        return configure_reject("buffer_mappings_recheck");
    }
    for (const auto& item : staged) {
        if (item.null_buffer) continue;
        if (!stable_owner(item)) return configure_reject("stable_owner");
    }
    for (const auto& item : staged_texels) {
        if (!stable_owner(item)) return configure_reject("stable_texel_owner");
    }

    std::vector<NativeComputeBufferBinding> accepted;
    accepted.reserve(staged.size() + staged_texels.size());
    accepted.insert(accepted.end(), staged.begin(), staged.end());
    accepted.insert(accepted.end(), staged_texels.begin(), staged_texels.end());

    VkDeviceSize descriptor_buffer_offset{};
    u32 descriptor_buffer_chunk{};
    u8* descriptor_buffer_host{};
    if (uses_descriptor_buffer) {
        const DescriptorBufferRing::Allocation allocation{
            descriptor_buffer_ring.Allocate(scheduler, descriptor_buffer_layout.size)};
        if (!allocation.host)
            return configure_reject("descriptor_buffer_alloc");
        descriptor_buffer_offset = allocation.offset;
        descriptor_buffer_chunk = allocation.chunk;
        descriptor_buffer_host = allocation.host;
    }
    // Match the optimized Switch 1 path: an empty native shader does not
    // acquire the legacy 1024-entry reservation or wait on a GPU worker
    // while BufferCache::mutex is held by the rasterizer.
    if (num_descriptor_entries == 0) {
        guest_descriptor_queue.AcquireKnownEmpty(uses_descriptor_buffer);
    } else {
        guest_descriptor_queue.Acquire(scheduler, num_descriptor_entries,
                                       uses_descriptor_buffer);
    }
    for (const auto& item : staged) {
        guest_descriptor_queue.AddBuffer(item.handle, item.address,
                                         item.offset, item.bytes);
    }
    // Texel views use the exact owner from the stable acquisition pass.
    // No ObtainBuffer call is permitted after CBUF/SSBO descriptor staging.
    for (size_t i = 0; i < staged_texels.size(); ++i) {
        const auto& item = staged_texels[i];
        Buffer* const buffer = stable_owner(item);
        if (!buffer) return configure_reject("texel_owner");
        buffer_cache.runtime.BindTextureBuffer(
            *buffer, static_cast<u32>(item.offset), item.bytes, texels[i].format);
    }
    // Match SPIR-V descriptor order: sampled then storage images after
    // CBUF/SSBO and texel buffers. Image owners survive until GPU fence.
    for (const auto& item : images) {
        if (item.storage)
            guest_descriptor_queue.AddImage(item.view);
        else
            guest_descriptor_queue.AddSampledImage(item.view, item.sampler);
    }
    // Do not mark any guest SSBO written yet. The renderer has not checked
    // whether the mutable QMD CBUF and TIC/TSC records still match their
    // capture after descriptor staging. It commits write tracking only
    // after that final check, immediately before recording vkCmdDispatch.

    if (guest_descriptor_queue.UpdateCount() != num_descriptor_entries) {
        LOG_CRITICAL(Render_Vulkan, "Native compute descriptor count mismatch: expected {}, got {}",
                     num_descriptor_entries, guest_descriptor_queue.UpdateCount());
        return configure_reject("descriptor_count");
    }
    const DescriptorUpdateEntry* const data = guest_descriptor_queue.UpdateData();
    const bool bind_descriptor_buffer =
        uses_descriptor_buffer &&
        scheduler.UpdateDescriptorBufferChunk(descriptor_buffer_chunk);
    if (uses_descriptor_buffer) {
        // The ring owns this exact mapped allocation until GPU retirement.
        WriteDescriptorBuffer(device, descriptor_buffer_layout,
                              data, descriptor_buffer_host);
    }
    scheduler.Record([this, data, descriptor_buffer_offset,
                      descriptor_buffer_chunk, bind_descriptor_buffer](
                         vk::CommandBuffer cmdbuf) {
        if (!pipeline) return;
        if (bind_descriptor_buffer) {
            cmdbuf.BindDescriptorBuffersEXT(
                descriptor_buffer_ring.BindingInfo(descriptor_buffer_chunk));
        }
        cmdbuf.BindPipeline(VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline);
        if (!descriptor_set_layout) return;
        if (uses_descriptor_buffer) {
            // The wrapper expects a typed u32 descriptor-binding index;
            // an int literal selects the generic vk::Span constructor.
            const u32 buffer_index{};
            cmdbuf.SetDescriptorBufferOffsetsEXT(
                VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline_layout,
                0, buffer_index, descriptor_buffer_offset);
        } else if (uses_push_descriptor) {
            cmdbuf.PushDescriptorSetWithTemplateKHR(
                *descriptor_update_template, *pipeline_layout, 0, data);
        } else {
            const VkDescriptorSet descriptor_set{descriptor_allocator.Commit()};
            device.GetLogical().UpdateDescriptorSet(
                descriptor_set, *descriptor_update_template, data);
            cmdbuf.BindDescriptorSets(
                VK_PIPELINE_BIND_POINT_COMPUTE, *pipeline_layout,
                0, descriptor_set, nullptr);
        }
    });
    buffer_bindings = std::move(accepted);
    // Binds the pipeline/descriptors only. The caller still must order and
    // record vkCmdDispatch, QMD semaphore and GPU fence via RasterizerVulkan.
    return true;
}
#endif

} // namespace Vulkan
