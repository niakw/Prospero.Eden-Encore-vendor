// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <bit>
#include <limits>
#include <new>
#include <utility>
#include <vector>
#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
#include <stdexcept>
#endif

#include <fmt/ranges.h>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/bit_util.h"
#include "common/common_types.h"
#include "common/literals.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

namespace Vulkan {
namespace {

using namespace Common::Literals;

// The cache index and VkBuffer capacity must be derived from the same full-width
// request. Reject sizes whose rounded power of two cannot be represented.
constexpr u32 CheckedStagingLevel(size_t size) {
    if (size == 0) {
        throw std::bad_alloc{};
    }
    const auto level = std::bit_width(size - 1);
    if (level >= std::numeric_limits<size_t>::digits ||
        level >= std::numeric_limits<VkDeviceSize>::digits) {
        throw std::bad_alloc{};
    }
    return static_cast<u32>(level);
}

// Maximum potential alignment of a Vulkan buffer
constexpr VkDeviceSize MAX_ALIGNMENT = 256;

// Stream buffer size in bytes
// *NIX drivers are more sensitive to increased buffers for streaming.
// Windows ones however, can intake bigger buffers and generally do not OOM.
// - GTX 960 on Windows will not OOM with 256mib
// - GT 1030 on ^NIX will OOM with 256mib
#if defined(__FreeBSD__)
constexpr VkDeviceSize MAX_STREAM_BUFFER_SIZE = 128_MiB;
#else
constexpr VkDeviceSize MAX_STREAM_BUFFER_SIZE = 256_MiB;
#endif

size_t GetStreamBufferSize(const Device& device) {
    if (!device.HasDebuggingToolAttached()) {
        return MAX_STREAM_BUFFER_SIZE;
    }

    VkDeviceSize size{0};
    bool has_device_local_host_visible_heap{};
    ForEachDeviceLocalHostVisibleHeap(device, [&size, &has_device_local_host_visible_heap](
                                                  size_t index, VkMemoryHeap& heap) {
        has_device_local_host_visible_heap = true;
        size = (std::max)(size, heap.size);
    });
    if (has_device_local_host_visible_heap) {
        // If rebar is not supported, cut the max heap size to 40%. This will allow 2 captures to be
        // loaded at the same time in RenderDoc. If rebar is supported, this shouldn't be an issue
        // as the heap will be much larger.
        if (size <= MAX_STREAM_BUFFER_SIZE) {
            size = size * 40 / 100;
        }
    } else {
        size = MAX_STREAM_BUFFER_SIZE;
    }
    return (std::min)(Common::AlignUp(size, MAX_ALIGNMENT), MAX_STREAM_BUFFER_SIZE);
}
} // Anonymous namespace

StagingBufferPool::StagingBufferPool(const Device& device_, MemoryAllocator& memory_allocator_,
                                     Scheduler& scheduler_)
    : device{device_}, memory_allocator{memory_allocator_}, scheduler{scheduler_},
      stream_buffer_size{GetStreamBufferSize(device)}, region_size{stream_buffer_size /
                                                                   StagingBufferPool::NUM_SYNCS} {
    VkBufferCreateInfo stream_ci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = stream_buffer_size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };
    if (device.IsExtTransformFeedbackSupported()) {
        stream_ci.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
    }
    if (device.IsBufferDeviceAddressSupported()) {
        stream_ci.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    stream_buffer = memory_allocator.CreateBuffer(stream_ci, MemoryUsage::Stream);
    if (device.HasDebuggingToolAttached()) {
        stream_buffer.SetObjectNameEXT("Stream Buffer");
    }
    if (device.IsBufferDeviceAddressSupported()) {
        stream_buffer_address = device.GetLogical().GetBufferDeviceAddress(*stream_buffer);
    }
    stream_pointer = stream_buffer.Mapped();
    ASSERT_MSG(!stream_pointer.empty(), "Stream buffer must be host visible!");
}

StagingBufferPool::~StagingBufferPool() = default;

StagingBufferRef StagingBufferPool::Request(size_t size, MemoryUsage usage, bool deferred) {
#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
    // Both the stream ring and fallback pool must stamp every new reservation.
    // The pool's existing CurrentTick/IsFree retirement policy is unchanged.
    if (request_generation_counter == (std::numeric_limits<u64>::max)()) {
        throw std::overflow_error("R2 staging request generation exhausted");
    }
    const u64 request_tick = scheduler.CurrentTick();
    if (!request_tick || (active_staging_tick && request_tick < active_staging_tick)) {
        throw std::out_of_range("R2: invalid staging submission tick");
    }
    if (active_staging_tick != request_tick) {
        // Do not discard an earlier tick's in-flight physical lease just
        // because the recording thread advanced to the next submission.
        // A ring/pool reuse across ticks is still unauthorized until the
        // real scheduler reports that older GPU tick completed.
        active_staging_tick = request_tick;
        std::erase_if(active_staging_requests, [&](const ActiveStagingRequest& old) {
            return scheduler.IsFree(old.submission_tick);
        });
    }
    // The stream allocator may advance its cursor/sync ticks before the
    // physical ledger refuses the reservation. Keep that admission
    // transactional: a rejected Request must not consume ring bookkeeping.
    const size_t iterator_before = iterator;
    const size_t used_before = used_iterator;
    const size_t free_before = free_iterator;
    const auto sync_before = sync_ticks;
    try {
    auto ref = !deferred && usage == MemoryUsage::Upload && size <= region_size
                   ? GetStreamBuffer(size)
                   : GetStagingBuffer(size, usage, deferred);
    // Only uploads can later reach CopyStagingUpload. The ledger is owned by
    // this actual pool; copies of the raw StagingBufferRef cannot authorize
    // themselves or a previously recycled ring slot.
    if (usage == MemoryUsage::Upload) {
        const VkDeviceSize bytes = ref.mapped_span.size_bytes();
        constexpr VkDeviceSize max_value = (std::numeric_limits<VkDeviceSize>::max)();
        const auto& backing = ref.backing_location;
        if (ref.buffer == VK_NULL_HANDLE || backing.memory == VK_NULL_HANDLE ||
            ref.offset > ref.backing_capacity ||
            bytes > ref.backing_capacity - ref.offset ||
            backing.offset > max_value - ref.offset ||
            bytes > max_value - (backing.offset + ref.offset)) {
            throw std::out_of_range("R2: invalid staging physical reservation");
        }
        const VkDeviceSize begin = backing.offset + ref.offset;
        const auto overlaps = [backing, begin, bytes](const ActiveStagingRequest& older) {
            return older.memory == backing.memory && bytes && older.bytes &&
                   begin < older.physical_begin + older.bytes &&
                   older.physical_begin < begin + bytes;
        };
        // A new allocation may not overwrite the same physical bytes while
        // an older same-tick copy could still be executing on the GPU.
        for (const auto& older : active_staging_requests) {
            if (overlaps(older) && !scheduler.IsFree(older.submission_tick)) {
                throw std::out_of_range("R2: same-tick staging physical reuse");
            }
        }
        constexpr size_t max_requests_per_tick = 16384;
        const auto replaced = std::count_if(active_staging_requests.begin(),
                                            active_staging_requests.end(), overlaps);
        if (active_staging_requests.size() - replaced >= max_requests_per_tick) {
            throw std::out_of_range("R2: staging reservation ledger full");
        }
        // Reserve BEFORE revoking any old authorization so allocation failure
        // leaves the ledger unchanged. The following erase and push cannot
        // allocate or throw for the trivial POD reservation type.
        active_staging_requests.reserve(active_staging_requests.size() + 1);
        std::erase_if(active_staging_requests, overlaps);
        active_staging_requests.push_back({
            .buffer = ref.buffer,
            .memory = backing.memory,
            .physical_begin = begin,
            .bytes = bytes,
            .generation = request_generation_counter + 1,
            .submission_tick = request_tick,
        });
    }
    ref.request_generation = ++request_generation_counter;
    ref.request_submission_tick = request_tick;
    return ref;
    } catch (...) {
        iterator = iterator_before;
        used_iterator = used_before;
        free_iterator = free_before;
        sync_ticks = sync_before;
        throw;
    }
#else
    if (!deferred && usage == MemoryUsage::Upload && size <= region_size) {
        return GetStreamBuffer(size);
    }
    return GetStagingBuffer(size, usage, deferred);
#endif
}

#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
bool StagingBufferPool::IsCurrentRequest(const StagingBufferRef& ref, u64 live_tick) const noexcept {
    if (!ref.request_generation || !ref.request_submission_tick ||
        ref.request_submission_tick != live_tick ||
        active_staging_tick != live_tick || ref.buffer == VK_NULL_HANDLE ||
        ref.backing_location.memory == VK_NULL_HANDLE ||
        ref.offset > ref.backing_capacity ||
        ref.mapped_span.size_bytes() > ref.backing_capacity - ref.offset) {
        return false;
    }
    constexpr VkDeviceSize max_value = (std::numeric_limits<VkDeviceSize>::max)();
    if (ref.backing_location.offset > max_value - ref.offset ||
        ref.mapped_span.size_bytes() > max_value - (ref.backing_location.offset + ref.offset)) {
        return false;
    }
    const VkDeviceSize begin = ref.backing_location.offset + ref.offset;
    return std::ranges::any_of(active_staging_requests, [&](const ActiveStagingRequest& active) {
        return active.buffer == ref.buffer &&
               active.memory == ref.backing_location.memory &&
               active.physical_begin == begin &&
               active.bytes == ref.mapped_span.size_bytes() &&
               active.generation == ref.request_generation &&
               active.submission_tick == live_tick;
    });
}
#endif

void StagingBufferPool::FreeDeferred(StagingBufferRef& ref) {
    auto& entries = GetCache(ref.usage)[ref.log2_level].entries;
    const auto is_this_one = [&ref](const StagingBuffer& entry) {
        return entry.index == ref.index;
    };
    auto it = std::find_if(entries.begin(), entries.end(), is_this_one);
    ASSERT(it != entries.end());
    ASSERT(it->deferred);
    it->tick = scheduler.CurrentTick();
    it->deferred = false;
}

void StagingBufferPool::TickFrame() {
    current_delete_level = (current_delete_level + 1) % NUM_LEVELS;

    ReleaseCache(MemoryUsage::DeviceLocal);
    ReleaseCache(MemoryUsage::Upload);
    ReleaseCache(MemoryUsage::Download);
}

StagingBufferRef StagingBufferPool::GetStreamBuffer(size_t size) {
#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
    // The last slot may leave free_iterator == stream_buffer_size.
    // Region(free_iterator)+1 then exceeds the 16-entry sync array, while
    // iterator+size has already reached the end and will wrap below.
    // Clamp the forward-only scan and never pass inverted iterators to
    // std::any_of. The subsequent wrap always checks region zero separately.
    const size_t active_begin = (std::min)(Region(free_iterator) + 1, NUM_SYNCS);
    const size_t active_end = (std::min)(Region(iterator + size) + 1, NUM_SYNCS);
    if (active_begin < active_end && AreRegionsActive(active_begin, active_end)) {
        return GetStagingBuffer(size, MemoryUsage::Upload);
    }
#else
    if (AreRegionsActive(Region(free_iterator) + 1,
                         (std::min)(Region(iterator + size) + 1, NUM_SYNCS))) {
        // Avoid waiting for the previous usages to be free
        return GetStagingBuffer(size, MemoryUsage::Upload);
    }
#endif
    const u64 current_tick = scheduler.CurrentTick();
    std::fill(sync_ticks.begin() + Region(used_iterator), sync_ticks.begin() + Region(iterator),
              current_tick);
    used_iterator = iterator;
    free_iterator = (std::max)(free_iterator, iterator + size);

    if (iterator + size >= stream_buffer_size) {
        std::fill(sync_ticks.begin() + Region(used_iterator), sync_ticks.begin() + NUM_SYNCS,
                  current_tick);
        used_iterator = 0;
        iterator = 0;
        free_iterator = size;

        if (AreRegionsActive(0, Region(size) + 1)) {
            // Avoid waiting for the previous usages to be free
            return GetStagingBuffer(size, MemoryUsage::Upload);
        }
    }
#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
    // A failed wrap-around reservation leaves iterator=0 and
    // free_iterator=size. On the next Request the original free_iterator+1
    // probe skips region 0 and could hand out still-active mapped bytes.
    // Recheck the exact region about to be returned, not just the previous
    // free_iterator frontier. Do not regress the normal fast path.
    if (iterator == 0 && free_iterator > 0 &&
        AreRegionsActive(0, (std::min)(Region(size) + 1, NUM_SYNCS))) {
        return GetStagingBuffer(size, MemoryUsage::Upload);
    }
#endif
    const size_t offset = iterator;
    iterator = Common::AlignUp(iterator + size, MAX_ALIGNMENT);
    return StagingBufferRef{
        .buffer = *stream_buffer,
        .device_address = stream_buffer_address,
        .offset = static_cast<VkDeviceSize>(offset),
        .mapped_span = stream_pointer.subspan(offset, size),
        .usage{},
        .log2_level{},
        .index{},
#ifdef PS5_NATIVE
        .backing_location = stream_buffer.Location(),
        .backing_capacity = stream_buffer_size,
#endif
    };
}

bool StagingBufferPool::AreRegionsActive(size_t region_begin, size_t region_end) const {
    const u64 gpu_tick = scheduler.GetMasterSemaphore().KnownGpuTick();
    return std::any_of(sync_ticks.begin() + region_begin, sync_ticks.begin() + region_end,
                       [gpu_tick](u64 sync_tick) { return gpu_tick < sync_tick; });
};

StagingBufferRef StagingBufferPool::GetStagingBuffer(size_t size, MemoryUsage usage,
                                                     bool deferred) {
    if (const std::optional<StagingBufferRef> ref = TryGetReservedBuffer(size, usage, deferred)) {
        return *ref;
    }
    return CreateStagingBuffer(size, usage, deferred);
}

std::optional<StagingBufferRef> StagingBufferPool::TryGetReservedBuffer(size_t size,
                                                                        MemoryUsage usage,
                                                                        bool deferred) {
    StagingBuffers& cache_level = GetCache(usage)[CheckedStagingLevel(size)];

    const auto is_free = [this](const StagingBuffer& entry) {
        return !entry.deferred && scheduler.IsFree(entry.tick);
    };
    auto& entries = cache_level.entries;
    const auto hint_it = entries.begin() + cache_level.iterate_index;
    auto it = std::find_if(entries.begin() + cache_level.iterate_index, entries.end(), is_free);
    if (it == entries.end()) {
        it = std::find_if(entries.begin(), hint_it, is_free);
        if (it == hint_it) {
            return std::nullopt;
        }
    }
    cache_level.iterate_index = std::distance(entries.begin(), it) + 1;
    it->tick = deferred ? (std::numeric_limits<u64>::max)() : scheduler.CurrentTick();
    ASSERT(!it->deferred);
    it->deferred = deferred;
    return it->Ref();
}

StagingBufferRef StagingBufferPool::CreateStagingBuffer(size_t size, MemoryUsage usage, bool deferred) {
    const u32 log2_size = CheckedStagingLevel(size);
    VkBufferCreateInfo buffer_ci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
        .size = VkDeviceSize{1} << log2_size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                 VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                 VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };
    if (device.IsExtTransformFeedbackSupported()) {
        buffer_ci.usage |= VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT;
    }
    if (device.IsBufferDeviceAddressSupported()) {
        buffer_ci.usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    vk::Buffer buffer = memory_allocator.CreateBuffer(buffer_ci, usage);
    if (device.HasDebuggingToolAttached()) {
        ++buffer_index;
        buffer.SetObjectNameEXT(fmt::format("Staging Buffer {}", buffer_index).c_str());
    }
    const std::span<u8> mapped_span = buffer.Mapped();
    const VkDeviceAddress buffer_address =
        device.IsBufferDeviceAddressSupported()
            ? device.GetLogical().GetBufferDeviceAddress(*buffer)
            : VkDeviceAddress{};
    StagingBuffer& entry = GetCache(usage)[log2_size].entries.emplace_back(StagingBuffer{
        .buffer = std::move(buffer),
        .device_address = buffer_address,
        .mapped_span = mapped_span,
        .usage = usage,
        .log2_level = log2_size,
        .index = unique_ids++,
        .tick = deferred ? (std::numeric_limits<u64>::max)() : scheduler.CurrentTick(),
        .deferred = deferred,
    });
    return entry.Ref();
}

StagingBufferPool::StagingBuffersCache& StagingBufferPool::GetCache(MemoryUsage usage) {
    switch (usage) {
    case MemoryUsage::DeviceLocal:
        return device_local_cache;
    case MemoryUsage::Upload:
        return upload_cache;
    case MemoryUsage::Download:
        return download_cache;
    default:
        ASSERT_MSG(false, "Invalid memory usage={}", usage);
        return upload_cache;
    }
}

void StagingBufferPool::ReleaseCache(MemoryUsage usage) {
    ReleaseLevel(GetCache(usage), current_delete_level);
}

void StagingBufferPool::ReleaseLevel(StagingBuffersCache& cache, size_t log2) {
    constexpr size_t deletions_per_tick = 16;
    auto& staging = cache[log2];
    auto& entries = staging.entries;
    const size_t old_size = entries.size();

    const auto is_deletable = [this](const StagingBuffer& entry) {
        return scheduler.IsFree(entry.tick);
    };
    const size_t begin_offset = staging.delete_index;
    const size_t end_offset = (std::min)(begin_offset + deletions_per_tick, old_size);
    const auto begin = entries.begin() + begin_offset;
    const auto end = entries.begin() + end_offset;
    entries.erase(std::remove_if(begin, end, is_deletable), end);

    const size_t new_size = entries.size();
    staging.delete_index += deletions_per_tick;
    if (staging.delete_index >= new_size) {
        staging.delete_index = 0;
    }
    if (staging.iterate_index > new_size) {
        staging.iterate_index = 0;
    }
}

} // namespace Vulkan
