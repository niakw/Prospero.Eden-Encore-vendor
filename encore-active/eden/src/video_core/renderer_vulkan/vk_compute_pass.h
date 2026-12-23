// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <optional>
#include <span>
#include <utility>

#include "common/common_types.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/renderer_vulkan/vk_descriptor_pool.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/texture_cache/types.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"
#include "video_core/texture_cache/accelerated_swizzle.h"

namespace VideoCommon {
struct SwizzleParameters;
}

namespace Vulkan {

using VideoCommon::Accelerated::BlockLinearSwizzle3DParams;

class Device;
class StagingBufferPool;
class Scheduler;
class Image;
struct StagingBufferRef;

class ComputePass {
public:
    explicit ComputePass(const Device& device, Scheduler& scheduler, DescriptorPool& descriptor_pool,
                         vk::Span<VkDescriptorSetLayoutBinding> bindings,
                         vk::Span<VkDescriptorUpdateTemplateEntry> templates,
                         const DescriptorBankInfo& bank_info,
                         vk::Span<VkPushConstantRange> push_constants, std::span<const u32> code,
                         std::optional<u32> optional_subgroup_size = std::nullopt);
    ~ComputePass();

protected:
    const Device& device;
    vk::DescriptorUpdateTemplate descriptor_template;
    vk::PipelineLayout layout;
    vk::Pipeline pipeline;
    vk::DescriptorSetLayout descriptor_set_layout;
    DescriptorAllocator descriptor_allocator;

private:
    vk::ShaderModule module;
};

// One admission contract for the index bind and its actual compute pass.
// The SSBO must start at an aligned address. Widen any leading bytes too,
// then bind past those converted bytes so guest firstIndex is unchanged.
struct Uint8IndexConversionPlan {
    VkDeviceSize input_offset{};
    u32 input_count{};
    VkDeviceSize output_size{};
    VkDeviceSize output_bias{};
};

[[nodiscard]] inline std::optional<Uint8IndexConversionPlan> PlanUint8IndexConversion(
    VkDeviceSize source_offset, u32 count, VkDeviceSize alignment,
    VkDeviceSize max_range, u32 max_groups) {
    if (count == 0 || alignment == 0) return std::nullopt;
    const VkDeviceSize bias = source_offset % alignment;
    if (bias > max_range || count > max_range - bias) return std::nullopt;
    const VkDeviceSize converted = bias + count;
    if (converted > u64{~u32{0}} || converted > max_range / sizeof(u16) ||
        (converted + 1023) / 1024 > max_groups) {
        return std::nullopt;
    }
    return Uint8IndexConversionPlan{
        .input_offset = source_offset - bias,
        .input_count = static_cast<u32>(converted),
        .output_size = converted * sizeof(u16),
        .output_bias = bias * sizeof(u16),
    };
}

class Uint8Pass final : public ComputePass {
public:
    explicit Uint8Pass(const Device& device_, Scheduler& scheduler_,
                       DescriptorPool& descriptor_pool_, StagingBufferPool& staging_buffer_pool_,
                       ComputePassDescriptorQueue& compute_pass_descriptor_queue_);
    ~Uint8Pass();

    /// Assemble uint8 indices into an uint16 index buffer
    /// Returns a pair with the staging buffer, and the offset where the assembled data is
    std::pair<VkBuffer, VkDeviceSize> Assemble(u32 num_vertices, VkBuffer src_buffer,
                                               VkDeviceSize src_offset);

private:
    Scheduler& scheduler;
    StagingBufferPool& staging_buffer_pool;
    ComputePassDescriptorQueue& compute_pass_descriptor_queue;
};

struct QuadIndexConversionPlan {
    VkDeviceSize input_offset{};
    VkDeviceSize input_size{};
    VkDeviceSize output_size{};
    u32 input_bias{};
    u32 index_shift{};
    u32 groups{};
};

[[nodiscard]] inline u64 QuadTriangleIndexCount(u32 count, bool strip) {
    if (count < 4) return 0;
    return (strip ? (u64{count} - 2) / 2 : u64{count} / 4) * 6;
}

// SSBOs read packed u32 words. Align the descriptor down, move firstIndex
// into the input element bias, and cover the last complete packed word.
[[nodiscard]] inline std::optional<QuadIndexConversionPlan> PlanQuadIndexConversion(
    Tegra::Engines::Maxwell3D::Regs::IndexFormat format, VkDeviceSize offset, u32 size,
    u32 first, u32 count, bool strip, VkDeviceSize alignment, VkDeviceSize max_range,
    u32 max_groups) {
    using Format = Tegra::Engines::Maxwell3D::Regs::IndexFormat;
    u32 shift;
    switch (format) {
    case Format::UnsignedByte: shift = 0; break;
    case Format::UnsignedShort: shift = 1; break;
    case Format::UnsignedInt: shift = 2; break;
    default: return std::nullopt;
    }
    const u64 element = u64{1} << shift;
    const u64 first_bytes = u64{first} * element;
    const u64 triangles = QuadTriangleIndexCount(count, strip);
    // Incomplete trailing vertices do not form quads and the conversion
    // shader never reads them. Use its exact last consumed index, not the
    // guest's unrounded count, when admitting the source byte range.
    const u64 complete_primitives = triangles / 6;
    const u64 consumed_indexes = strip ? complete_primitives * 2 + 2
                                       : complete_primitives * 4;
    const u64 used = consumed_indexes * element;
    if (!alignment || !triangles || offset % element != 0 ||
        first_bytes > size || used > size - first_bytes ||
        offset > ~u64{0} - first_bytes) return std::nullopt;
    // Vulkan storage alignment is a power of two; uint[] also needs 4 bytes.
    const u64 aligned = alignment < 4 ? 4 : alignment;
    const u64 start = offset + first_bytes;
    const u64 bias = start % aligned;
    if (bias > max_range || used > max_range - bias ||
        bias > ~u64{0} - used - 3) return std::nullopt;
    const u64 input_size = (bias + used + 3) & ~u64{3};
    const u64 output_size = triangles * sizeof(u32);
    const u64 groups = (triangles / 6 + 1023) / 1024;
    if (input_size > max_range || input_size > ~u32{0} ||
        output_size > max_range || output_size > ~u32{0} || groups > max_groups ||
        start - bias > ~u64{0} - input_size) return std::nullopt;
    return QuadIndexConversionPlan{start - bias, input_size, output_size,
                                   static_cast<u32>(bias / element), shift,
                                   static_cast<u32>(groups)};
}

class QuadIndexedPass final : public ComputePass {
public:
    explicit QuadIndexedPass(const Device& device_, Scheduler& scheduler_,
                             DescriptorPool& descriptor_pool_,
                             StagingBufferPool& staging_buffer_pool_,
                             ComputePassDescriptorQueue& compute_pass_descriptor_queue_);
    ~QuadIndexedPass();

    std::pair<VkBuffer, VkDeviceSize> Assemble(
        const QuadIndexConversionPlan& plan, VkBuffer src_buffer, bool is_strip);

private:
    Scheduler& scheduler;
    StagingBufferPool& staging_buffer_pool;
    ComputePassDescriptorQueue& compute_pass_descriptor_queue;
};

class ConditionalRenderingResolvePass final : public ComputePass {
public:
    explicit ConditionalRenderingResolvePass(
        const Device& device_, Scheduler& scheduler_, DescriptorPool& descriptor_pool_,
        ComputePassDescriptorQueue& compute_pass_descriptor_queue_);

    void Resolve(VkBuffer dst_buffer, VkBuffer src_buffer, VkDeviceSize src_offset, bool compare_to_zero);

private:
    Scheduler& scheduler;
    ComputePassDescriptorQueue& compute_pass_descriptor_queue;
};

class QueriesPrefixScanPass final : public ComputePass {
public:
    explicit QueriesPrefixScanPass(const Device& device_, Scheduler& scheduler_,
                                   DescriptorPool& descriptor_pool_,
                                   ComputePassDescriptorQueue& compute_pass_descriptor_queue_);

    void Run(VkBuffer accumulation_buffer, VkBuffer dst_buffer, VkBuffer src_buffer,
             size_t first_slot, size_t slot_count, bool read_carry);

private:
    Scheduler& scheduler;
    ComputePassDescriptorQueue& compute_pass_descriptor_queue;
};

class ASTCDecoderPass final : public ComputePass {
public:
    explicit ASTCDecoderPass(const Device& device_, Scheduler& scheduler_,
                             DescriptorPool& descriptor_pool_,
                             StagingBufferPool& staging_buffer_pool_,
                             ComputePassDescriptorQueue& compute_pass_descriptor_queue_,
                             MemoryAllocator& memory_allocator_);
    ~ASTCDecoderPass();

    // Explicit layer ranges record commands only; the staging owner must Finish
    // before releasing or reusing their input. A zero count queues whole-image
    // decodes for one host submit; TickFrame flushes the remaining batch.
    void Assemble(Image& image, const StagingBufferRef& map,
                  std::span<const VideoCommon::SwizzleParameters> swizzles, bool native_tiling,
                  u32 first_layer = 0, u32 layer_count = 0);
#ifdef EDEN_NS2_ASTC_LAYER_DECODE
    void AssembleLayers(Image& image, const StagingBufferRef& map,
                        std::span<const VideoCommon::SwizzleParameters> swizzles,
                        std::span<const u32> layers, bool native_tiling);
#endif
    /// Submits decodes still sitting in the current command buffer. The present path already
    /// submits that buffer, so this is a no-op once the frame has been flushed.
    void FlushPending();

private:
    void SubmitQueuedDecodes();

    Scheduler& scheduler;
    StagingBufferPool& staging_buffer_pool;
    ComputePassDescriptorQueue& compute_pass_descriptor_queue;
    MemoryAllocator& memory_allocator;
    u32 queued_decodes{};
    size_t queued_bytes{};
};

class BlockLinearUnswizzle3DPass final : public ComputePass {
public:
    explicit BlockLinearUnswizzle3DPass(const Device& device_, Scheduler& scheduler_,
                             DescriptorPool& descriptor_pool_,
                             StagingBufferPool& staging_buffer_pool_,
                             ComputePassDescriptorQueue& compute_pass_descriptor_queue_);
    ~BlockLinearUnswizzle3DPass();

    void Unswizzle(Image& image,
                   const StagingBufferRef& swizzled,
                   std::span<const VideoCommon::SwizzleParameters> swizzles,
                   u32 z_start, u32 z_count, bool native_tiling = false);

    void UnswizzleChunk(
        Image& image,
        const StagingBufferRef& swizzled,
        const VideoCommon::SwizzleParameters& sw,
        const BlockLinearSwizzle3DParams& params,
        u32 blocks_x, u32 blocks_y,
        u32 z_start, u32 z_count, bool native_tiling);

private:
    Scheduler& scheduler;
    StagingBufferPool& staging_buffer_pool;
    ComputePassDescriptorQueue& compute_pass_descriptor_queue;
};

} // namespace Vulkan
