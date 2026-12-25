// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <exception>
#include <vector>
#include "common/scope_exit.h"

#include <boost/container/small_vector.hpp>
#include <fmt/format.h>

#include "video_core/renderer_vulkan/pipeline_helper.h"
#include "video_core/renderer_vulkan/pipeline_statistics.h"
#include "video_core/renderer_vulkan/vk_buffer_cache.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_compute_storage_layout.h"
#include "video_core/renderer_vulkan/vk_descriptor_pool.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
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

using Shader::ImageBufferDescriptor;
using Shader::Backend::SPIRV::RESCALING_LAYOUT_WORDS_OFFSET;
using Tegra::Texture::TexturePair;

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
    bool build_handed_off = false;
    SCOPE_EXIT {
        if (!build_handed_off && shader_notify) {
            shader_notify->MarkShaderComplete();
        }
    };
    std::copy_n(info.constant_buffer_used_sizes.begin(), uniform_buffer_sizes.size(),
                uniform_buffer_sizes.begin());
    num_descriptor_entries = NumDescriptorEntries(info);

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

    auto func{[this, shader_notify, pipeline_statistics] {
        SCOPE_EXIT {
            if (shader_notify) {
                shader_notify->MarkShaderComplete();
            }
            std::scoped_lock lock{build_mutex};
            is_built.store(true, std::memory_order_release);
            build_condvar.notify_all();
        };
        try {
            const VkPipelineShaderStageRequiredSubgroupSizeCreateInfoEXT subgroup_size_ci{
                .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO_EXT,
                .pNext = nullptr,
                .requiredSubgroupSize = GuestWarpSize,
            };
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
                        device.IsExtSubgroupSizeControlSupported() ? &subgroup_size_ci : nullptr,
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
            if (pipeline && GPU::Logging::IsActive()) {
                GPU::Logging::GPULogger::GetInstance().LogPipelineStateChange(
                    "ComputePipeline created");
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
    if (thread_worker) {
        thread_worker->QueueWork(std::move(func));
        build_handed_off = true;
    } else {
        build_handed_off = true;
        func();
    }
}

ComputePipeline::~ComputePipeline() {
    // The portable worker also holds this pipeline while compiling: wait
    // until build callback publication before freeing shader/layout handles.
    if (!is_built.load(std::memory_order_acquire)) {
        std::unique_lock lock{build_mutex};
        build_condvar.wait(lock, [this] {
            return is_built.load(std::memory_order_acquire);
        });
    }
}

bool ComputePipeline::Configure(Tegra::Engines::KeplerCompute& kepler_compute,
                                Tegra::MemoryManager& gpu_memory, Scheduler& scheduler,
                                BufferCache& buffer_cache, TextureCache& texture_cache) {
    // Do not mutate guest resource bindings for an already failed pipeline.
    if (is_built.load(std::memory_order_acquire) && !pipeline) {
        return false;
    }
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
    guest_descriptor_queue.Acquire(scheduler, num_descriptor_entries, uses_descriptor_buffer);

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

    texture_cache.SynchronizeDescriptors(true);

    boost::container::small_vector<VideoCommon::ImageViewInOut, 64> views;
    boost::container::small_vector<VideoCommon::SamplerId, 64> samplers;

    const bool via_header_index{qmd.linked_tsc != 0};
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
                // Advance the secondary only for a proved shared-index table.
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

            VideoCommon::SamplerId sampler = texture_cache.GetSamplerId(handle.second, true);
            samplers.push_back(sampler);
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

    if (!is_built.load(std::memory_order_acquire)) {
        // Wait for the pipeline to be built
        scheduler.Record([this](vk::CommandBuffer) {
            std::unique_lock lock{build_mutex};
            build_condvar.wait(lock, [this] { return is_built.load(std::memory_order::relaxed); });
        });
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
        const DescriptorBufferRing::Allocation alloc{
            descriptor_buffer_ring.Allocate(scheduler, descriptor_buffer_layout.size)};
        if (!alloc.host) {
            LOG_DEBUG(Render_Vulkan, "Failed to reserve descriptor memory, skipping dispatch");
            return false;
        }
        WriteDescriptorBuffer(device, descriptor_buffer_layout, descriptor_data, alloc.host);
        descriptor_buffer_offset = alloc.offset;
        descriptor_buffer_chunk = alloc.chunk;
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

} // namespace Vulkan
