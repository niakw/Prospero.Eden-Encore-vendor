#include "performance.h"
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include "dev_vulkan.h"
#include <array>
#include <cstring>
#include <limits>
#include <new>
#include <span>
#include <vector>

#include "video_core/buffer_cache/buffer_cache_base.h"
#include "video_core/renderer_vulkan/vk_buffer_cache.h"
#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
#include "video_core/renderer_vulkan/ns2_staging_upload_bounds.h"
#include <stdexcept>
#endif

#include "video_core/renderer_vulkan/maxwell_to_vk.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_memory_allocator.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"
#include "video_core/texture_cache/util.h"

namespace Vulkan {
namespace {
VkBufferCopy MakeBufferCopy(const VideoCommon::BufferCopy& copy) {
    return VkBufferCopy{
        .srcOffset = copy.src_offset,
        .dstOffset = copy.dst_offset,
        .size = copy.size,
    };
}

VkIndexType IndexTypeFromNumElements(const Device& device, u32 num_elements) {
    if (num_elements <= 0xff && device.IsExtIndexTypeUint8Supported()) {
        return VK_INDEX_TYPE_UINT8_EXT;
    }
    if (num_elements <= 0xffff) {
        return VK_INDEX_TYPE_UINT16;
    }
    return VK_INDEX_TYPE_UINT32;
}

size_t BytesPerIndex(VkIndexType index_type) {
    switch (index_type) {
    case VK_INDEX_TYPE_UINT8_EXT:
        return 1;
    case VK_INDEX_TYPE_UINT16:
        return 2;
    case VK_INDEX_TYPE_UINT32:
        return 4;
    default:
        ASSERT_MSG(false, "Invalid index type={}", index_type);
        return 1;
    }
}

vk::Buffer CreateBuffer(const Device& device, const MemoryAllocator& memory_allocator, u64 size,
                        VkDeviceSize sparse_alignment) {
    VkBufferUsageFlags flags =
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
        VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT |
        VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    if (device.IsExtTransformFeedbackSupported()) {
        flags |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
    }
    if (device.IsExtConditionalRendering()) {
        flags |= VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT;
    }
    if (device.IsBufferDeviceAddressSupported()) {
        flags |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    const VkBufferCreateInfo buffer_ci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = size,
        .usage = flags,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };
    if (sparse_alignment > 1) {
        return memory_allocator.CreateBuffer(buffer_ci, MemoryUsage::DeviceLocal, sparse_alignment);
    }
    return memory_allocator.CreateBuffer(buffer_ci, MemoryUsage::DeviceLocal);
}
} // Anonymous namespace

Buffer::Buffer(BufferCacheRuntime& runtime, VideoCommon::NullBufferParams null_params)
    : VideoCommon::BufferBase(null_params), scheduler{&runtime.scheduler}, tracker{4096} {
    if (runtime.device.HasNullDescriptor()) {
        return;
    }
    device = &runtime.device;
    buffer = runtime.CreateNullBuffer();
    is_null = true;
    if (device->IsBufferDeviceAddressSupported()) {
        device_address = device->GetLogical().GetBufferDeviceAddress(*buffer);
    }
}

Buffer::Buffer(BufferCacheRuntime& runtime, DAddr cpu_addr_, u64 size_bytes_,
               bool sparse_compatible_)
    : VideoCommon::BufferBase(cpu_addr_, size_bytes_), device{&runtime.device},
      scheduler{&runtime.scheduler},
      buffer{CreateBuffer(*device, runtime.memory_allocator, SizeBytes(),
                          runtime.SparseAlignmentFor(sparse_compatible_))},
      tracker{SizeBytes()} {
    sparse_compatible = sparse_compatible_;
    if (runtime.device.HasDebuggingToolAttached()) {
        buffer.SetObjectNameEXT(fmt::format("Buffer {:#x}", CpuAddr()).c_str());
    }
    if (device->IsBufferDeviceAddressSupported()) {
        device_address = device->GetLogical().GetBufferDeviceAddress(*buffer);
    }
}

void Buffer::MarkUsage(u64 offset, u64 size) noexcept {
    tracker.Track(offset, size);
    last_usage_tick = scheduler->CurrentTick();
}

VkBufferView Buffer::View(u32 offset, u32 size, VideoCore::Surface::PixelFormat format) {
    if (!device) {
        // Null buffer supported, return a null descriptor
        return VK_NULL_HANDLE;
    } else if (is_null) {
        // A physical substitute is not a null descriptor. Keep the view
        // within its allocation and provide a valid format for an unset slot.
        offset = 0;
        size = FALLBACK_BUFFER_SIZE;
        if (format == VideoCore::Surface::PixelFormat::Invalid) {
            format = VideoCore::Surface::PixelFormat::R8_UNORM;
        }
    }
    const auto it{std::ranges::find_if(views, [offset, size, format](const BufferView& view) {
        return offset == view.offset && size == view.size && format == view.format;
    })};
    if (it != views.end()) {
        return *it->handle;
    }
    views.push_back({
        .offset = offset,
        .size = size,
        .format = format,
        .handle = device->GetLogical().CreateBufferView({
            .sType = VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .buffer = *buffer,
            .format = MaxwellToVK::SurfaceFormat(*device, FormatType::Buffer, false, format).format,
            .offset = offset,
            .range = is_null ? VK_WHOLE_SIZE : static_cast<VkDeviceSize>(size),
        }),
    });
    return *views.back().handle;
}

class QuadIndexBuffer {
public:
    QuadIndexBuffer(const Device& device_, MemoryAllocator& memory_allocator_,
                    Scheduler& scheduler_, StagingBufferPool& staging_pool_)
        : device{device_}, memory_allocator{memory_allocator_}, scheduler{scheduler_},
          staging_pool{staging_pool_} {}

    virtual ~QuadIndexBuffer() = default;

    void UpdateBuffer(u32 num_indices_) {
        // Lichii #414: the old LUT can remain referenced by recorded GPU
        // commands. Reclaim it only after its real submission tick completes,
        // rather than stalling all GPU work on every index-buffer growth.
        while (!retired_buffers.empty() && scheduler.IsFree(retired_buffers.front().first)) {
            retired_buffers.erase(retired_buffers.begin());
        }
        if (num_indices_ <= num_indices) {
            return;
        }

        if (buffer) {
            retired_buffers.emplace_back(scheduler.CurrentTick(), std::move(buffer));
        }

        // Geometric growth avoids repeatedly replacing the LUT for small
        // draw-count increases. Do not overflow the guest-provided u32 count.
        const u32 headroom = std::numeric_limits<u32>::max() - num_indices;
        const u32 grown = num_indices + (std::min)(num_indices / 2, headroom);
        num_indices = (std::max)(num_indices_, grown);
        index_type = IndexTypeFromNumElements(device, num_indices);

        const u32 num_quads = GetQuadsNum(num_indices);
        const u64 num_triangle_indices = u64{num_quads} * 6;
        const u32 num_first_offset_copies = VerticesPerStep();
        const size_t bytes_per_index = BytesPerIndex(index_type);
        const size_t size_bytes = num_triangle_indices * bytes_per_index * num_first_offset_copies;
        const VkBufferCreateInfo buffer_ci = {
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .size = size_bytes,
            .usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
        };
        buffer = memory_allocator.CreateBuffer(buffer_ci, MemoryUsage::DeviceLocal);
        if (device.HasDebuggingToolAttached()) {
            buffer.SetObjectNameEXT("Quad LUT");
        }

        const bool host_visible = buffer.IsHostVisible();
        const StagingBufferRef staging = [&] {
            if (host_visible) {
                return StagingBufferRef{};
            }
            return staging_pool.Request(size_bytes, MemoryUsage::Upload);
        }();

        u8* staging_data = host_visible ? buffer.Mapped().data() : staging.mapped_span.data();
        const size_t quad_size = bytes_per_index * 6;

        for (u32 first = 0; first < num_first_offset_copies; ++first) {
            for (u32 quad = 0; quad < num_quads; ++quad) {
                MakeAndUpdateIndices(staging_data, quad_size, quad, first);
                staging_data += quad_size;
            }
        }

        if (!host_visible) {
            scheduler.RequestOutsideRenderPassOperationContext();
            scheduler.Record([src_buffer = staging.buffer, src_offset = staging.offset,
                              dst_buffer = *buffer, size_bytes](vk::CommandBuffer cmdbuf) {
                const VkBufferCopy copy{
                    .srcOffset = src_offset,
                    .dstOffset = 0,
                    .size = size_bytes,
                };
                const VkBufferMemoryBarrier write_barrier{
                    .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
                    .pNext = nullptr,
                    .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                    .dstAccessMask = VK_ACCESS_INDEX_READ_BIT,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .buffer = dst_buffer,
                    .offset = 0,
                    .size = size_bytes,
                };
                cmdbuf.CopyBuffer(src_buffer, dst_buffer, copy);
                cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                                       VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, write_barrier);
            });
        } else {
            buffer.Flush();
        }
    }

    void BindBuffer(u32 first) {
        const VkIndexType index_type_ = index_type;
        const size_t sub_first_offset = static_cast<size_t>(first % VerticesPerStep()) * GetQuadsNum(num_indices);
        const size_t offset =
            (sub_first_offset + first / VerticesPerStep()) * 6ULL * BytesPerIndex(index_type);
        scheduler.Record([buffer_ = *buffer, index_type_, offset](vk::CommandBuffer cmdbuf) {
            cmdbuf.BindIndexBuffer(buffer_, offset, index_type_);
        });
    }

protected:
    virtual u32 VerticesPerStep() const = 0;
    virtual u32 GetQuadsNum(u32 num_indices) const = 0;

    virtual void MakeAndUpdateIndices(u8* staging_data, size_t quad_size, u32 quad, u32 first) = 0;

    const Device& device;
    MemoryAllocator& memory_allocator;
    Scheduler& scheduler;
    StagingBufferPool& staging_pool;

    vk::Buffer buffer{};
    std::vector<std::pair<u64, vk::Buffer>> retired_buffers;
    MemoryCommit memory_commit{};
    VkIndexType index_type{};
    u32 num_indices = 0;
};

class QuadArrayIndexBuffer : public QuadIndexBuffer {
public:
    QuadArrayIndexBuffer(const Device& device_, MemoryAllocator& memory_allocator_,
                         Scheduler& scheduler_, StagingBufferPool& staging_pool_)
        : QuadIndexBuffer(device_, memory_allocator_, scheduler_, staging_pool_) {}

    ~QuadArrayIndexBuffer() = default;

private:
    u32 VerticesPerStep() const override { return 4; }
    u32 GetQuadsNum(u32 num_indices_) const override {
        return num_indices_ / 4;
    }

    template <typename T>
    static std::array<T, 6> MakeIndices(u32 quad, u32 first) {
        std::array<T, 6> indices{0, 1, 2, 0, 2, 3};
        for (T& index : indices) {
            index = static_cast<T>(first + index + quad * 4);
        }
        return indices;
    }

    void MakeAndUpdateIndices(u8* staging_data, size_t quad_size, u32 quad, u32 first) override {
        switch (index_type) {
        case VK_INDEX_TYPE_UINT8_EXT:
            std::memcpy(staging_data, MakeIndices<u8>(quad, first).data(), quad_size);
            break;
        case VK_INDEX_TYPE_UINT16:
            std::memcpy(staging_data, MakeIndices<u16>(quad, first).data(), quad_size);
            break;
        case VK_INDEX_TYPE_UINT32:
            std::memcpy(staging_data, MakeIndices<u32>(quad, first).data(), quad_size);
            break;
        default:
            ASSERT(false);
            break;
        }
    }
};

class QuadStripIndexBuffer : public QuadIndexBuffer {
public:
    QuadStripIndexBuffer(const Device& device_, MemoryAllocator& memory_allocator_,
                         Scheduler& scheduler_, StagingBufferPool& staging_pool_)
        : QuadIndexBuffer(device_, memory_allocator_, scheduler_, staging_pool_) {}

    ~QuadStripIndexBuffer() = default;

private:
    u32 VerticesPerStep() const override { return 2; }
    u32 GetQuadsNum(u32 num_indices_) const override {
        return num_indices_ >= 4 ? (num_indices_ - 2) / 2 : 0;
    }

    template <typename T>
    static std::array<T, 6> MakeIndices(u32 quad, u32 first) {
        std::array<T, 6> indices{0, 3, 1, 0, 2, 3};
        for (T& index : indices) {
            index = static_cast<T>(first + index + quad * 2);
        }
        return indices;
    }

    void MakeAndUpdateIndices(u8* staging_data, size_t quad_size, u32 quad, u32 first) override {
        switch (index_type) {
        case VK_INDEX_TYPE_UINT8_EXT:
            std::memcpy(staging_data, MakeIndices<u8>(quad, first).data(), quad_size);
            break;
        case VK_INDEX_TYPE_UINT16:
            std::memcpy(staging_data, MakeIndices<u16>(quad, first).data(), quad_size);
            break;
        case VK_INDEX_TYPE_UINT32:
            std::memcpy(staging_data, MakeIndices<u32>(quad, first).data(), quad_size);
            break;
        default:
            ASSERT(false);
            break;
        }
    }
};

BufferCacheRuntime::BufferCacheRuntime(const Device& device_, MemoryAllocator& memory_allocator_,
                                       Scheduler& scheduler_, StagingBufferPool& staging_pool_,
                                       GuestDescriptorQueue& guest_descriptor_queue_,
                                       ComputePassDescriptorQueue& compute_pass_descriptor_queue,
                                       DescriptorPool& descriptor_pool)
    : device{device_}, memory_allocator{memory_allocator_}, scheduler{scheduler_},
      staging_pool{staging_pool_}, guest_descriptor_queue{guest_descriptor_queue_},
      quad_index_pass(device, scheduler, descriptor_pool, staging_pool,
                      compute_pass_descriptor_queue),
      multi_range_buffers(device_) {
    const VkDriverIdKHR driver_id = device.GetDriverID();
    limit_dynamic_storage_buffers = driver_id == VK_DRIVER_ID_QUALCOMM_PROPRIETARY ||
                                    driver_id == VK_DRIVER_ID_ARM_PROPRIETARY;
    if (limit_dynamic_storage_buffers) {
        max_dynamic_storage_buffers = device.GetMaxDescriptorSetStorageBuffersDynamic();
    }    
    if (device.SupportsUint8Indices()) {
        uint8_pass = std::make_unique<Uint8Pass>(device, scheduler, descriptor_pool, staging_pool,
                                                 compute_pass_descriptor_queue);
    }
    quad_array_index_buffer = std::make_shared<QuadArrayIndexBuffer>(device_, memory_allocator_,
                                                                     scheduler_, staging_pool_);
    quad_strip_index_buffer = std::make_shared<QuadStripIndexBuffer>(device_, memory_allocator_,
                                                                     scheduler_, staging_pool_);
}

StagingBufferRef BufferCacheRuntime::UploadStagingBuffer(size_t size) {
#ifdef PS5_NATIVE
    auto map = staging_pool.Request(size, MemoryUsage::Upload);
    // A mapped CPU span alone does not prove a valid Vulkan buffer handle.
    if (size != 0 && (!map.buffer || map.mapped_span.size_bytes() < size)) {
        throw std::bad_alloc{};
    }
    return map;
#else
    return staging_pool.Request(size, MemoryUsage::Upload);
#endif
}

StagingBufferRef BufferCacheRuntime::DownloadStagingBuffer(size_t size, bool deferred) {
#ifdef PS5_NATIVE
    auto map = staging_pool.Request(size, MemoryUsage::Download, deferred);
    if (size != 0 && (!map.buffer || map.mapped_span.size_bytes() < size)) {
        if (deferred && map.buffer) staging_pool.FreeDeferred(map);
        throw std::bad_alloc{};
    }
    return map;
#else
    return staging_pool.Request(size, MemoryUsage::Download, deferred);
#endif
}

VkFormat BufferCacheRuntime::TexelBufferFormat(VideoCore::Surface::PixelFormat format) const {
    return MaxwellToVK::SurfaceFormat(device, FormatType::Buffer, false, format).format;
}

void BufferCacheRuntime::FreeDeferredStagingBuffer(StagingBufferRef& ref) {
    staging_pool.FreeDeferred(ref);
}

u64 BufferCacheRuntime::GetDeviceLocalMemory() const {
    return device.GetDeviceLocalMemory();
}

u64 BufferCacheRuntime::GetDeviceMemoryUsage() const {
    return device.GetDeviceMemoryUsage();
}

bool BufferCacheRuntime::CanReportMemoryUsage() const {
    return device.CanReportMemoryUsage();
}

u32 BufferCacheRuntime::GetUniformBufferAlignment() const {
    return static_cast<u32>(device.GetUniformBufferAlignment());
}

u32 BufferCacheRuntime::GetStorageBufferAlignment() const {
    return static_cast<u32>(device.GetStorageBufferAlignment());
}

#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
BufferCacheRuntime::~BufferCacheRuntime() noexcept {
    if (!deleted_gpu_buffers.Outstanding()) return;
    try {
        // Synchronize and retire before the runtime (and its retained owners)
        // are destroyed. A device-lost exception must never free live VkBuffers.
        scheduler.Finish();
        deleted_gpu_buffers.RetireCompleted(
            scheduler.GetMasterSemaphore().KnownGpuTick());
        if (deleted_gpu_buffers.Outstanding())
            deleted_gpu_buffers.AbandonUnsafeOwners();
    } catch (...) {
        deleted_gpu_buffers.AbandonUnsafeOwners();
    }
}

void BufferCacheRuntime::RetainDeletedBuffer(Buffer& deleted) {
    // Allocate a stable heap owner before moving from SlotVector. If the
    // allocation fails, the original slot remains unchanged.
    auto owner = std::make_unique<Buffer>(std::move(deleted));
    try {
        const u64 submit_tick = scheduler.CurrentTick();
        const auto reclaim_completed = [&] {
            const u64 completed_tick = scheduler.GetMasterSemaphore().KnownGpuTick();
            // Retire completed aliases before their source allocations. Use a
            // source snapshot no newer than the alias retirement snapshot.
            const u64 oldest_pending = deleted_gpu_buffers.OldestTick();
            if (oldest_pending && oldest_pending <= completed_tick) {
                multi_range_buffers.DrainRetired(scheduler);
                deleted_gpu_buffers.RetireCompleted(completed_tick);
            }
            return completed_tick;
        };
        reclaim_completed();
        if (deleted_gpu_buffers.TryRetain(std::move(owner), submit_tick))
            return;
        const u64 oldest = deleted_gpu_buffers.OldestTick();
        // The helper admits same-tick overflow. Pressure from earlier work
        // may wait for an already-submitted tick, never Finish the draw.
        if (!oldest || oldest >= submit_tick || submit_tick != scheduler.CurrentTick())
            throw std::runtime_error("R2: invalid GPU retirement tick");
        scheduler.Wait(oldest);
        if (reclaim_completed() < oldest ||
            !deleted_gpu_buffers.TryRetain(std::move(owner), submit_tick))
            throw std::runtime_error("R2: GPU retirement admission failed");
    } catch (...) {
        // Submission failure / device loss: never destroy a possibly live
        // Vulkan owner. The application error path handles the exception.
        (void)owner.release();
        throw;
    }
}
#endif

void BufferCacheRuntime::TickFrame(Common::SlotVector<Buffer>& slot_buffers) noexcept {
#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
    // Reclaim even with no resident buffers or with the final guest channel
    // already gone; this is *real* completion, not elapsed host frames.
    if (deleted_gpu_buffers.Outstanding())
        deleted_gpu_buffers.RetireCompleted(
            scheduler.GetMasterSemaphore().KnownGpuTick());
#endif
#ifdef PS5_NATIVE
    // No tracked buffers: avoid even the GPU-completion semaphore snapshot.
    if (slot_buffers.begin() == slot_buffers.end()) {
        return;
    }
#endif
    // One monotone GPU completion snapshot per pass instead of an atomic load
    // per resident buffer. A completion during this pass is reclaimed next frame.
#ifdef PS5_NATIVE
    // Idle resident buffers have zero usage ticks after retirement. Defer the
    // GPU completion query until a nonzero tick actually needs inspection,
    // rather than probing every rendered frame with no outstanding usage.
    u64 completed_tick = 0;
    bool sampled_completed_tick = false;
#else
    const u64 completed_tick = scheduler.GetMasterSemaphore().KnownGpuTick();
#endif
    for (auto it = slot_buffers.begin(); it != slot_buffers.end(); it++) {
#ifdef PS5_NATIVE
        // ResetUsageTracking resets the tick to zero. Don't rescan usage pages
        // or query driver completion for any already retired buffer.
        const u64 last_tick = it->LastUsageTick();
        if (last_tick == 0) {
            continue;
        }
        if (!sampled_completed_tick) {
            completed_tick = scheduler.GetMasterSemaphore().KnownGpuTick();
            sampled_completed_tick = true;
        }
        if (last_tick <= completed_tick) {
#else
        if (it->LastUsageTick() <= completed_tick) {
#endif
            it->ResetUsageTracking();
        }
    }
}

u64 BufferCacheRuntime::CurrentTick() {
    return scheduler.CurrentTick();
}

bool BufferCacheRuntime::IsFree(u64 tick) {
    return scheduler.IsFree(tick);
}

void BufferCacheRuntime::Wait(u64 tick) {
    { auto timer = Eden::Performance::VulkanTimer(7); scheduler.Wait(tick); }
}

void BufferCacheRuntime::Finish() {
    { auto timer = Eden::Performance::VulkanTimer(7); scheduler.Finish(); }
}

bool BufferCacheRuntime::CanReorderUpload(const Buffer& buffer,
                                          std::span<const VideoCommon::BufferCopy> copies) {
    if (Settings::values.disable_buffer_reorder) {
        return false;
    }
    const bool can_use_upload_cmdbuf =
        std::ranges::all_of(copies, [&](const VideoCommon::BufferCopy& copy) {
            return !buffer.IsRegionUsed(copy.dst_offset, copy.size);
        });
    return can_use_upload_cmdbuf;
}

#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
void BufferCacheRuntime::CopyStagingUpload(const Buffer& destination,
                                            const StagingBufferRef& staging,
                                            std::span<const VideoCommon::BufferCopy> copies,
                                            bool barrier, bool can_reorder_upload) {
    const auto record = scheduler.SnapshotR2Recording();
    const auto dst = destination.GetNativeBackingSnapshot();
    const auto& src = staging.backing_location;
    if (dst.handle == VK_NULL_HANDLE || staging.buffer == VK_NULL_HANDLE ||
        dst.memory == VK_NULL_HANDLE || src.memory == VK_NULL_HANDLE)
        throw std::out_of_range("R2: missing physical owner");
    const NS2Research::StagingUploadBounds bounds{
        .staging_offset = staging.offset,
        .mapped_bytes = static_cast<std::uint64_t>(staging.mapped_span.size_bytes()),
        .staging_capacity = staging.backing_capacity,
        .staging_binding_offset = src.offset,
        .destination_capacity = dst.capacity,
        .destination_binding_offset = dst.binding_offset,
        .same_memory = src.memory == dst.memory,
    };
    for (const auto& copy : copies) {
        if (!NS2Research::VerifyStagingUploadCopy(
                bounds, {copy.src_offset, copy.dst_offset, copy.size}))
            throw std::out_of_range("R2: copy outside verified staging/destination spans");
    }
    // A reservation from another recording tick (or without a generation)
    // may refer to memory already recycled by the staging ring/pool. Merely
    // disabling upload reordering would still allow copying stale bytes.
    // Reject it BEFORE scheduling any Vulkan copy command.
    if (!NS2Research::IsCurrentStagingRequest(
            staging.request_generation, staging.request_submission_tick,
            record.submission_tick) ||
        !staging_pool.IsCurrentRequest(staging, record.submission_tick))
        throw std::out_of_range("R2: stale staging reservation epoch");
    // A recording-context change can still select the ordered path.
    // Neither check authorizes cross-command batching or new barriers.
    const bool same_recording = scheduler.R2RecordingStillCurrent(record);
    const bool may_reorder = can_reorder_upload && same_recording;
    // The common inline-upload case contains one region. Preserve its exact
    // old fast path without initializing the 64-slot region accumulator.
    if (copies.size() < 2) {
        CopyBuffer(dst.handle, staging.buffer, copies, barrier, may_reorder);
        return;
    }
    // One existing vkCmdCopyBuffer may already contain many regions. Merge
    // only physically verified adjacent source AND destination spans within
    // this same call, preserving the original command's barriers/order.
    // If the bounded builder fills up, the exact original list is used.
    NS2Research::StagingRegionCoalescer<64> fused;
    bool fully_captured = true;
    for (const auto& copy : copies) {
        if (!fused.Append(bounds, {copy.src_offset, copy.dst_offset, copy.size})) {
            fully_captured = false;
            break;
        }
    }
    if (fully_captured && fused.Size() < copies.size()) {
        boost::container::small_vector<VideoCommon::BufferCopy, 8> compact;
        compact.reserve(fused.Size());
        for (const auto& copy : fused.Copies()) {
            compact.push_back({.src_offset = copy.source_offset,
                               .dst_offset = copy.destination_offset,
                               .size = copy.bytes});
        }
        CopyBuffer(dst.handle, staging.buffer,
                   std::span<const VideoCommon::BufferCopy>{compact.data(), compact.size()},
                   barrier, may_reorder);
    } else {
        CopyBuffer(dst.handle, staging.buffer, copies, barrier, may_reorder);
    }
}
#endif

void BufferCacheRuntime::CopyBuffer(VkBuffer dst_buffer, VkBuffer src_buffer,
                                    std::span<const VideoCommon::BufferCopy> copies, bool barrier,
                                    bool can_reorder_upload) {
    if (dst_buffer == VK_NULL_HANDLE || src_buffer == VK_NULL_HANDLE) {
        return;
    }
#ifdef PS5_NATIVE
    // Vulkan copies require at least one region. An empty batch is a
    // no-op unless the caller explicitly requested synchronization.
    // Preserve both barriers without recording an invalid zero-region copy,
    // including when a staging upload would otherwise bypass the barriers.
    if (copies.empty()) {
        if (barrier) {
            PreCopyBarrier();
            PostCopyBarrier();
        }
        return;
    }
#endif
    static constexpr VkMemoryBarrier READ_BARRIER{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
    };
    static constexpr VkMemoryBarrier WRITE_BARRIER{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
    };

    // Measuring a popular game, this number never exceeds the specified size once data is warmed up
#ifdef PS5_NATIVE
    // Zero-sized VkBufferCopy regions are invalid Vulkan commands. Build the
    // batch in one pass, retaining order and the original barrier contract.
    boost::container::small_vector<VkBufferCopy, 8> vk_copies;
    vk_copies.reserve(copies.size());
    for (const auto& copy : copies) {
        if (copy.size != 0) {
            vk_copies.push_back(MakeBufferCopy(copy));
        }
    }
    if (vk_copies.empty()) {
        if (barrier) {
            PreCopyBarrier();
            PostCopyBarrier();
        }
        return;
    }
#else
    boost::container::small_vector<VkBufferCopy, 8> vk_copies(copies.size());
    std::ranges::transform(copies, vk_copies.begin(), MakeBufferCopy);
#endif
#ifdef PS5_NATIVE
    // An explicit transfer barrier cannot be represented by the reordered
    // upload queue. Keep its copy and synchronization in the ordered stream.
    if (src_buffer == staging_pool.StreamBuf() && can_reorder_upload && !barrier) {
#else
    if (src_buffer == staging_pool.StreamBuf() && can_reorder_upload) {
#endif
        scheduler.RecordWithUploadBuffer([src_buffer, dst_buffer, vk_copies = std::move(vk_copies)](
                                             vk::CommandBuffer, vk::CommandBuffer upload_cmdbuf) {
            upload_cmdbuf.CopyBuffer(src_buffer, dst_buffer, VideoCommon::FixSmallVectorADL(vk_copies));
        });
        return;
    }

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([src_buffer, dst_buffer, vk_copies = std::move(vk_copies), barrier](vk::CommandBuffer cmdbuf) {
        if (barrier) {
            cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,
                                   VK_PIPELINE_STAGE_TRANSFER_BIT, 0, READ_BARRIER);
        }
        cmdbuf.CopyBuffer(src_buffer, dst_buffer, VideoCommon::FixSmallVectorADL(vk_copies));
        if (barrier) {
            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                                   vk::PIPELINE_STAGE_GRAPHICS_COMPUTE, 0, WRITE_BARRIER);
        }
    });
}

void BufferCacheRuntime::PreCopyBarrier() {
    static constexpr VkMemoryBarrier READ_BARRIER{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
    };
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([](vk::CommandBuffer cmdbuf) {
        cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0, READ_BARRIER);
    });
}

void BufferCacheRuntime::PostCopyBarrier() {
    static constexpr VkMemoryBarrier WRITE_BARRIER{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
    };
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([](vk::CommandBuffer cmdbuf) {
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, vk::PIPELINE_STAGE_GRAPHICS_COMPUTE,
                               0, WRITE_BARRIER);
    });
}

void BufferCacheRuntime::BarrierBeforeIndirectRead() {
        static constexpr VkMemoryBarrier barrier{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
        };
        scheduler.RequestOutsideRenderPassOperationContext();
        scheduler.Record([](vk::CommandBuffer command) {
            command.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,
                                    VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, barrier);
        });
    }

void BufferCacheRuntime::BarrierBeforeIndexRead() {
    static constexpr VkMemoryBarrier barrier{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_INDEX_READ_BIT,
    };
    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([](vk::CommandBuffer command) {
        command.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,
                                VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, barrier);
    });
}

void BufferCacheRuntime::ClearBuffer(VkBuffer dest_buffer, u32 offset, size_t size, u32 value) {
    if (dest_buffer == VK_NULL_HANDLE) {
        return;
    }
#ifdef PS5_NATIVE
    // A zero-length fill has no memory side effects and is invalid for
    // vkCmdFillBuffer. Do not record a transfer or its redundant barriers.
    if (size == 0) {
        return;
    }
#endif
    static constexpr VkMemoryBarrier READ_BARRIER{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
    };
    static constexpr VkMemoryBarrier WRITE_BARRIER{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
    };

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([dest_buffer, offset, size, value](vk::CommandBuffer cmdbuf) {
        cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER, VK_PIPELINE_STAGE_TRANSFER_BIT,
                               0, READ_BARRIER);
        cmdbuf.FillBuffer(dest_buffer, offset, size, value);
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, vk::PIPELINE_STAGE_GRAPHICS_COMPUTE,
                               0, WRITE_BARRIER);
    });
}

VkBuffer BufferCacheRuntime::PrepareMultiRangeIndirectBuffer(u64 key) {
    if (multi_range_sources.empty() || multi_range_total == 0) {
        return VK_NULL_HANDLE;
    }
    const MultiRangeRef ref = multi_range_buffers.Get(device, scheduler, memory_allocator, key,
                                                      multi_range_sources, multi_range_total, false, true);
    if (ref.handle == VK_NULL_HANDLE) {
        return VK_NULL_HANDLE;
    }
    if (ref.needs_gather) {
        PreCopyBarrier();
        VkDeviceSize dst_offset = 0;
#ifdef PS5_NATIVE
        // One command can copy multiple non-overlapping slices from the
        // same source buffer. Group adjacent owner runs in an eight-entry
        // stack batch, never reorder guest bytes or change the barrier pair.
        // A different source, or a full batch, flushes in FIFO order.
        VkBuffer grouped_source = VK_NULL_HANDLE;
        std::array<VideoCommon::BufferCopy, 8> grouped_copies{};
        std::size_t grouped_count = 0;
        const auto flush_group = [&] {
            if (grouped_count == 0) return;
            CopyBuffer(ref.handle, grouped_source,
                       std::span<const VideoCommon::BufferCopy>{grouped_copies.data(), grouped_count},
                       false);
            grouped_count = 0;
        };
        for (const MultiRangeSource& source : multi_range_sources) {
            // Consecutive guest ranges that also occupy adjacent bytes in
            // the SAME source buffer are one Vulkan region, not merely one
            // scheduler command. Get() already checked each size and
            // destination sum against the allocated gathered-buffer extent.
            if (grouped_count && source.handle == grouped_source) {
                auto& last = grouped_copies[grouped_count - 1];
                if (last.src_offset + last.size == source.offset &&
                    last.dst_offset + last.size == dst_offset) {
                    last.size += size_t(source.size);
                    dst_offset += source.size;
                    continue;
                }
            }
            if (source.handle != grouped_source || grouped_count == grouped_copies.size())
                flush_group();
            grouped_source = source.handle;
            grouped_copies[grouped_count++] = VideoCommon::BufferCopy{
                .src_offset = u64(source.offset),
                .dst_offset = u64(dst_offset),
                .size = size_t(source.size),
            };
            dst_offset += source.size;
        }
        flush_group();
#else
        for (const MultiRangeSource& source : multi_range_sources) {
            const std::array<VideoCommon::BufferCopy, 1> copy{VideoCommon::BufferCopy{
                .src_offset = u64(source.offset),
                .dst_offset = u64(dst_offset),
                .size = size_t(source.size),
            }};
            CopyBuffer(ref.handle, source.handle, copy, false);
            dst_offset += source.size;
        }
#endif
        PostCopyBarrier();
        multi_range_buffers.MarkGathered(key);
    }
    // Indirect draws do not consume shader-descriptor queue slots.
    return ref.handle;
}

bool BufferCacheRuntime::BindMultiRangeStorageBuffer(u64 key, bool is_written) {
    if (::Eden::DevVulkan::disable_multi_range) {
        return false;
    }
    if (multi_range_sources.empty() || multi_range_total == 0) {
        return false;
    }
#ifdef PS5_NATIVE
    // A gathered buffer cannot be bound for GPU writes. If sparse binding
    // is unavailable globally, don't construct and cache a doomed Vulkan
    // fallback allocation just to reject it below while holding cache locks.
    if (is_written && !multi_range_buffers.use_sparse) {
        return false;
    }
#endif
    const MultiRangeRef ref = multi_range_buffers.Get(device, scheduler, memory_allocator, key,
                                                     multi_range_sources, multi_range_total, is_written);
    if (ref.handle == VK_NULL_HANDLE) {
        return false;
    }
    if (is_written && !ref.sparse) {
        return false;
    }
    if (ref.needs_gather) {
        PreCopyBarrier();
        VkDeviceSize dst_offset = 0;
#ifdef PS5_NATIVE
        // One command can copy multiple non-overlapping slices from the
        // same source buffer. Group adjacent owner runs in an eight-entry
        // stack batch, never reorder guest bytes or change the barrier pair.
        // A different source, or a full batch, flushes in FIFO order.
        VkBuffer grouped_source = VK_NULL_HANDLE;
        std::array<VideoCommon::BufferCopy, 8> grouped_copies{};
        std::size_t grouped_count = 0;
        const auto flush_group = [&] {
            if (grouped_count == 0) return;
            CopyBuffer(ref.handle, grouped_source,
                       std::span<const VideoCommon::BufferCopy>{grouped_copies.data(), grouped_count},
                       false);
            grouped_count = 0;
        };
        for (const MultiRangeSource& source : multi_range_sources) {
            // Consecutive guest ranges that also occupy adjacent bytes in
            // the SAME source buffer are one Vulkan region, not merely one
            // scheduler command. Get() already checked each size and
            // destination sum against the allocated gathered-buffer extent.
            if (grouped_count && source.handle == grouped_source) {
                auto& last = grouped_copies[grouped_count - 1];
                if (last.src_offset + last.size == source.offset &&
                    last.dst_offset + last.size == dst_offset) {
                    last.size += size_t(source.size);
                    dst_offset += source.size;
                    continue;
                }
            }
            if (source.handle != grouped_source || grouped_count == grouped_copies.size())
                flush_group();
            grouped_source = source.handle;
            grouped_copies[grouped_count++] = VideoCommon::BufferCopy{
                .src_offset = u64(source.offset),
                .dst_offset = u64(dst_offset),
                .size = size_t(source.size),
            };
            dst_offset += source.size;
        }
        flush_group();
#else
        for (const MultiRangeSource& source : multi_range_sources) {
            const std::array<VideoCommon::BufferCopy, 1> copy{VideoCommon::BufferCopy{
                .src_offset = u64(source.offset),
                .dst_offset = u64(dst_offset),
                .size = size_t(source.size),
            }};
            CopyBuffer(ref.handle, source.handle, copy, false);
            dst_offset += source.size;
        }
#endif
        PostCopyBarrier();
        multi_range_buffers.MarkGathered(key);
    }
    guest_descriptor_queue.AddBuffer(ref.handle, ref.address, 0, ref.size);
    return true;
}

bool BufferCacheRuntime::CanBindIndexBuffer(PrimitiveTopology topology, IndexFormat format,
                                           u64 offset, u32 size, u32 first,
                                           u32 count, u64 backing_size) const {
    const bool quads = topology == PrimitiveTopology::Quads ||
                       topology == PrimitiveTopology::QuadStrip;
    const bool widen = format == IndexFormat::UnsignedByte &&
                       !device.IsExtIndexTypeUint8Supported();
    if (quads) {
        if (count < 4) return true;
        const auto plan = PlanQuadIndexConversion(format, offset, size, first, count,
            topology == PrimitiveTopology::QuadStrip, device.GetStorageBufferAlignment(),
            device.GetMaxStorageBufferRange(), device.GetMaxComputeWorkGroupCount()[0]);
        return plan && plan->input_offset <= backing_size &&
               plan->input_size <= backing_size - plan->input_offset;
    }
    if (!widen) return true;
    // Host compute descriptors are storage-buffer ranges. A conversion
    // must not wrap a size, exceed the device range or dispatch limit.
    return uint8_pass && PlanUint8IndexConversion(
        offset, size, device.GetStorageBufferAlignment(),
        device.GetMaxStorageBufferRange(), device.GetMaxComputeWorkGroupCount()[0]).has_value();
}

void BufferCacheRuntime::BindIndexBuffer(PrimitiveTopology topology, IndexFormat index_format,
                                         u32 first, u32 num_indices, VkBuffer buffer,
                                         u64 offset, u32 size) {
    VkIndexType vk_index_type = MaxwellToVK::IndexFormat(index_format);
    VkDeviceSize vk_offset = offset;
    VkBuffer vk_buffer = buffer;
    if (topology == PrimitiveTopology::Quads || topology == PrimitiveTopology::QuadStrip) {
        vk_index_type = VK_INDEX_TYPE_UINT32;
        const bool strip = topology == PrimitiveTopology::QuadStrip;
        const auto plan = PlanQuadIndexConversion(index_format, offset, size, first, num_indices,
            strip, device.GetStorageBufferAlignment(), device.GetMaxStorageBufferRange(),
            device.GetMaxComputeWorkGroupCount()[0]);
        if (plan) {
            std::tie(vk_buffer, vk_offset) = quad_index_pass.Assemble(*plan, buffer, strip);
        } else {
            // Incomplete primitive: no conversion and no stale index binding.
            ReserveNullBuffer();
            vk_buffer = *null_buffer;
            vk_offset = 0;
        }
    } else if (vk_index_type == VK_INDEX_TYPE_UINT8_EXT && !device.IsExtIndexTypeUint8Supported()) {
        vk_index_type = VK_INDEX_TYPE_UINT16;
        if (uint8_pass) {
            std::tie(vk_buffer, vk_offset) = uint8_pass->Assemble(size, buffer, offset);
        } else if (device.GetDriverID() == VK_DRIVER_ID_QUALCOMM_PROPRIETARY) {
            ReserveNullBuffer();
            vk_buffer = *null_buffer;
            vk_offset = 0;
        }
    }
    if (vk_buffer == VK_NULL_HANDLE) {
        // Vulkan doesn't support null index buffers. Replace it with our own null buffer.
        ReserveNullBuffer();
        vk_buffer = *null_buffer;
#ifdef PS5_NATIVE
        // The fallback buffer is small. A stale guest index
        // offset must not survive the handle substitution or Vulkan may
        // bind beyond that allocation (same rule as null vertex/TFB).
        vk_offset = 0;
#endif
    }
    scheduler.Record([vk_buffer, vk_offset, vk_index_type](vk::CommandBuffer cmdbuf) {
        cmdbuf.BindIndexBuffer(vk_buffer, vk_offset, vk_index_type);
    });
}

void BufferCacheRuntime::BindQuadIndexBuffer(PrimitiveTopology topology, u32 first, u32 count) {
    // A quad or quad strip requires four vertices for one primitive.
    // Avoid creating a zero-size index LUT for incomplete draws.
    if (count < 4 || u64{first} + count > ~u32{0} ||
        QuadTriangleIndexCount(count, topology == PrimitiveTopology::QuadStrip) > ~u32{0}) {
        ReserveNullBuffer();
        scheduler.Record([this](vk::CommandBuffer cmdbuf) {
            cmdbuf.BindIndexBuffer(*null_buffer, 0, VK_INDEX_TYPE_UINT32);
        });
        return;
    }

    if (topology == PrimitiveTopology::Quads) {
        quad_array_index_buffer->UpdateBuffer(first + count);
        quad_array_index_buffer->BindBuffer(first);
    } else if (topology == PrimitiveTopology::QuadStrip) {
        quad_strip_index_buffer->UpdateBuffer(first + count);
        quad_strip_index_buffer->BindBuffer(first);
    }
}

void BufferCacheRuntime::BindVertexBuffer(u32 index, VkBuffer buffer, u64 offset, u32 size, u32 stride) {
    if (index >= device.GetMaxVertexInputBindings()) {
        return;
    }
    if (device.IsExtExtendedDynamicStateSupported()) {
        scheduler.Record([index, buffer, offset, size, stride](vk::CommandBuffer cmdbuf) {
            const VkDeviceSize vk_offset = buffer != VK_NULL_HANDLE ? offset : 0;
            const VkDeviceSize vk_size = buffer != VK_NULL_HANDLE ? size : VK_WHOLE_SIZE;
            const VkDeviceSize vk_stride = stride;
            cmdbuf.BindVertexBuffers2EXT(index, 1, &buffer, &vk_offset, &vk_size, &vk_stride);
        });
    } else {
        if (!device.HasNullDescriptor() && buffer == VK_NULL_HANDLE) {
            ReserveNullBuffer();
            buffer = *null_buffer;
            offset = 0;
        }
        scheduler.Record([index, buffer, offset](vk::CommandBuffer cmdbuf) {
            cmdbuf.BindVertexBuffer(index, buffer, offset);
        });
    }
}

void BufferCacheRuntime::BindVertexBuffers(VideoCommon::HostBindings<Buffer>& bindings) {
    // Reject a reversed/empty/out-of-device-range draw BEFORE resolving guest
    // vertex handles or reserving substitute null buffers under cache locks.
    const u32 device_max = device.GetMaxVertexInputBindings();
    const u32 min_binding = (std::min)(bindings.min_index, device_max);
    const u32 max_binding = (std::min)(bindings.max_index, device_max);
    // Do not wrap a reversed binding range into a huge Vulkan binding count.
    if (max_binding <= min_binding) {
        return;
    }
    const u32 binding_count = max_binding - min_binding;
#ifdef PS5_NATIVE
    // Do not resolve or allocate handles for indices the device cannot bind.
    // Both buffer-cache producers keep all host vectors aligned to the range.
    // Reject malformed input before a deferred Vulkan command can read it.
    if (bindings.buffers.size() < binding_count ||
        bindings.offsets.size() < binding_count ||
        bindings.sizes.size() < binding_count ||
        bindings.strides.size() < binding_count) {
        return;
    }
    const u32 handle_count = binding_count;
#else
    const u32 handle_count = static_cast<u32>(bindings.buffers.size());
#endif
    boost::container::static_vector<VkBuffer, VideoCommon::NUM_VERTEX_BUFFERS> buffer_handles(handle_count);
    for (u32 i = 0; i < handle_count; ++i) {
        auto handle = bindings.buffers[i]->Handle();
        if (handle == VK_NULL_HANDLE) {
            bindings.offsets[i] = 0;
            bindings.sizes[i] = VK_WHOLE_SIZE;
            if (!device.HasNullDescriptor()) {
                ReserveNullBuffer();
                handle = *null_buffer;
            }
        }
        buffer_handles[i] = handle;
    }
    if (device.IsExtExtendedDynamicStateSupported()) {
        scheduler.Record([bindings_ = std::move(bindings), buffer_handles_ = std::move(buffer_handles), binding_count](vk::CommandBuffer cmdbuf) {
            cmdbuf.BindVertexBuffers2EXT(bindings_.min_index, binding_count, buffer_handles_.data(), bindings_.offsets.data(), bindings_.sizes.data(), bindings_.strides.data());
        });
    } else {
        scheduler.Record([bindings_ = std::move(bindings), buffer_handles_ = std::move(buffer_handles), binding_count](vk::CommandBuffer cmdbuf) {
            cmdbuf.BindVertexBuffers(bindings_.min_index, binding_count, buffer_handles_.data(), bindings_.offsets.data());
        });
    }
}

void BufferCacheRuntime::BindTransformFeedbackBuffer(u32 index, VkBuffer buffer, u64 offset,
                                                     u32 size) {
    if (!device.IsExtTransformFeedbackSupported()) {
        // Already logged in the rasterizer
        return;
    }
    if (buffer == VK_NULL_HANDLE) {
        // Vulkan doesn't support null transform feedback buffers.
        // Replace it with our own null buffer.
        ReserveNullBuffer();
        buffer = *null_buffer;
        offset = 0;
        size = 0;
    }
    scheduler.Record([index, buffer, offset, size](vk::CommandBuffer cmdbuf) {
        const VkDeviceSize vk_offset = offset;
        const VkDeviceSize vk_size = size;
        cmdbuf.BindTransformFeedbackBuffersEXT(index, 1, &buffer, &vk_offset, &vk_size);
    });
}

void BufferCacheRuntime::BindTransformFeedbackBuffers(VideoCommon::HostBindings<Buffer>& bindings) {
    if (!device.IsExtTransformFeedbackSupported()) {
        // Already logged in the rasterizer
        return;
    }
#ifdef PS5_NATIVE
    // The guest may unbind transform feedback entirely or supply an invalid
    // binding table. Do not record a zero-count Vulkan command, construct an
    // over-capacity static_vector or read a missing offset/size under cache locks.
    const size_t binding_count = bindings.buffers.size();
    if (binding_count == 0 || binding_count > VideoCommon::NUM_VERTEX_BUFFERS ||
        bindings.offsets.size() < binding_count ||
        bindings.sizes.size() < binding_count) {
        return;
    }
#endif
    boost::container::static_vector<VkBuffer, VideoCommon::NUM_VERTEX_BUFFERS> buffer_handles(bindings.buffers.size());
    for (u32 i = 0; i < bindings.buffers.size(); ++i) {
        auto handle = bindings.buffers[i]->Handle();
        if (handle == VK_NULL_HANDLE) {
            ReserveNullBuffer();
            handle = *null_buffer;
            bindings.offsets[i] = 0;
            bindings.sizes[i] = 0;
        }
        buffer_handles[i] = handle;
    }
    scheduler.Record([bindings_ = std::move(bindings), buffer_handles_ = std::move(buffer_handles)](vk::CommandBuffer cmdbuf) {
        cmdbuf.BindTransformFeedbackBuffersEXT(0, u32(buffer_handles_.size()), buffer_handles_.data(), bindings_.offsets.data(), bindings_.sizes.data());
    });
}

VkBuffer BufferCacheRuntime::NullStorageBuffer() {
    ReserveNullBuffer();
    return *null_buffer;
}

void BufferCacheRuntime::ReserveNullBuffer() {
    if (!null_buffer) {
        null_buffer = CreateNullBuffer();
    }
}

vk::Buffer BufferCacheRuntime::CreateNullBuffer() {
    VkBufferCreateInfo create_info{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = FALLBACK_BUFFER_SIZE,
        .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                 VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                 VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
                 VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };
    if (device.IsExtTransformFeedbackSupported()) {
        create_info.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
    }
    if (device.IsBufferDeviceAddressSupported()) {
        create_info.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    vk::Buffer ret = memory_allocator.CreateBuffer(create_info, MemoryUsage::DeviceLocal);
    if (device.HasDebuggingToolAttached()) {
        ret.SetObjectNameEXT("Null buffer");
    }

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([buffer = *ret](vk::CommandBuffer cmdbuf) {
        cmdbuf.FillBuffer(buffer, 0, VK_WHOLE_SIZE, 0);
        // The substitute may be read as geometry, a descriptor or an indirect
        // buffer. Publish the initialization before any subsequent consumer.
        constexpr VkMemoryBarrier initialized{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        };
        cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                               VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, initialized);
    });

    return ret;
}

} // namespace Vulkan
