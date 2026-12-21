#include "buffer_pages.h"
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
#include <exception>
#endif
#include <memory>
#include <numeric>

#include "common/range_sets.inc"
#include "video_core/buffer_cache/buffer_cache_base.h"
#include "video_core/native_graphics_cbuf_bounds.h"
#include "video_core/guest_memory.h"
#include "video_core/host1x/gpu_device_memory_manager.h"
#include "video_core/texture_cache/util.h"

namespace VideoCommon {

using Core::DEVICE_PAGESIZE;

// Validate the full indirect command ABI before any cache owner is acquired.
// Multi-draw must fit both the guest byte span and Vulkan/GL's 32-bit arguments;
// single draws legitimately use stride=0. Byte-count draws read one u32, while
// their stride is the vertex size, not the distance between command records.
[[nodiscard]] constexpr bool IsValidIndirectDrawCommandSpan(
    size_t size, size_t draw_count, size_t stride, bool indexed, bool byte_count,
    bool has_count_buffer) noexcept {
    constexpr size_t max_abi_value = static_cast<size_t>((std::numeric_limits<u32>::max)());
    if (size == 0 || size > max_abi_value || draw_count == 0 ||
        draw_count > max_abi_value || stride > max_abi_value ||
        (!byte_count && (stride % sizeof(u32)) != 0)) {
        return false;
    }
    if (byte_count) {
        return !indexed && !has_count_buffer && stride != 0 && size >= sizeof(u32);
    }
    const size_t command_bytes = (indexed ? 5U : 4U) * sizeof(u32);
    if (size < command_bytes) {
        return false;
    }
    if (draw_count == 1) {
        return true;
    }
    // Never multiply a guest-controlled count by a stride before checking
    // that the final complete command fits; trailing padding is not required.
    return stride >= command_bytes &&
           draw_count - 1 <= (size - command_bytes) / stride;
}

static_assert(IsValidIndirectDrawCommandSpan(16, 1, 0, false, false, false));
static_assert(IsValidIndirectDrawCommandSpan(20, 1, 0, true, false, false));
static_assert(IsValidIndirectDrawCommandSpan(44, 2, 24, true, false, true));
static_assert(IsValidIndirectDrawCommandSpan(4, 1, 12, false, true, false));
static_assert(IsValidIndirectDrawCommandSpan(4, 1, 3, false, true, false));
static_assert(!IsValidIndirectDrawCommandSpan(40, 2, 24, true, false, true));
static_assert(!IsValidIndirectDrawCommandSpan(15, 1, 0, false, false, false));
static_assert(!IsValidIndirectDrawCommandSpan(16, 2, 0, false, false, false));
static_assert(!IsValidIndirectDrawCommandSpan(4, 1, 0, false, true, false));
static_assert(!IsValidIndirectDrawCommandSpan(4, 1, 12, false, true, true));
static_assert(!IsValidIndirectDrawCommandSpan(16, 1, 2, false, false, false));
static_assert(!IsValidIndirectDrawCommandSpan(16, size_t{~u32{0}} + 1ULL, 0,
                                               false, false, false));

// SSBO descriptors are read as two u64 words. Prove the entire descriptor
// address before using a guest-supplied CBUF offset for either graphics or compute.
[[nodiscard]] constexpr bool IsValidSsboDescriptorAddress(GPUVAddr base, u32 offset,
                                                           u32 descriptor_bytes = 16) noexcept {
    constexpr GPUVAddr max_addr = (std::numeric_limits<GPUVAddr>::max)();
    if (descriptor_bytes != sizeof(u64) && descriptor_bytes != 2 * sizeof(u64)) {
        return false;
    }
    return base <= max_addr - offset &&
           base + offset <= max_addr - (descriptor_bytes - 1);
}

static_assert(IsValidSsboDescriptorAddress(0, 0));
static_assert(IsValidSsboDescriptorAddress((std::numeric_limits<GPUVAddr>::max)() - 15, 0));
static_assert(!IsValidSsboDescriptorAddress((std::numeric_limits<GPUVAddr>::max)() - 14, 0));
static_assert(!IsValidSsboDescriptorAddress((std::numeric_limits<GPUVAddr>::max)(), 16));
static_assert(IsValidSsboDescriptorAddress((std::numeric_limits<GPUVAddr>::max)() - 7, 0, 8));
static_assert(!IsValidSsboDescriptorAddress((std::numeric_limits<GPUVAddr>::max)() - 7, 0, 16));

// Transform feedback writes guest memory. A wrapped or scattered GMMU span
// cannot be represented by one host buffer starting at the first page.
[[nodiscard]] constexpr bool IsValidTransformFeedbackSpan(GPUVAddr base, u64 offset,
                                                           u32 size) noexcept {
    constexpr GPUVAddr max_addr = (std::numeric_limits<GPUVAddr>::max)();
    return size != 0 && offset <= max_addr - base &&
           size <= max_addr - (base + offset);
}

static_assert(IsValidTransformFeedbackSpan(0, 0, 16));
static_assert(IsValidTransformFeedbackSpan(128, 16, 16));
static_assert(!IsValidTransformFeedbackSpan(0, 0, 0));
static_assert(!IsValidTransformFeedbackSpan((std::numeric_limits<GPUVAddr>::max)(), 1, 16));
static_assert(!IsValidTransformFeedbackSpan((std::numeric_limits<GPUVAddr>::max)() - 3, 0, 8));

// Native vertex-stream extents are 64-bit before reduction to the host
// cache's u32 length. Refuse an overflowed guest endpoint instead of
// accepting the wrapped low address as another GPU allocation.
[[nodiscard]] constexpr bool IsValidVertexStreamEnd(GPUVAddr begin, u64 size) noexcept {
    return size != 0 && size <= (std::numeric_limits<GPUVAddr>::max)() - begin;
}

static_assert(IsValidVertexStreamEnd(0, 1));
static_assert(IsValidVertexStreamEnd((std::numeric_limits<GPUVAddr>::max)() - 1, 1));
static_assert(!IsValidVertexStreamEnd((std::numeric_limits<GPUVAddr>::max)(), 1));
static_assert(!IsValidVertexStreamEnd(0, 0));

template <class P>
BufferCache<P>::BufferCache(Tegra::MaxwellDeviceMemoryManager& device_memory_, Runtime& runtime_)
    : runtime{runtime_}, device_memory{device_memory_}, memory_tracker{device_memory} {
    // Ensure the first slot is used for the null buffer
    void(slot_buffers.insert(runtime, NullBufferParams{}));
    gpu_modified_ranges.Clear();
    inline_buffer_id = NULL_BUFFER_ID;
#ifdef YUZU_LEGACY
    immediately_free = (Settings::values.vram_usage_mode.GetValue() == Settings::VramUsageMode::Aggressive);
#endif
    if (!runtime.CanReportMemoryUsage()) {
        minimum_memory = DEFAULT_EXPECTED_MEMORY;
        critical_memory = DEFAULT_CRITICAL_MEMORY;
        return;
    }

    const s64 device_local_memory = static_cast<s64>(runtime.GetDeviceLocalMemory());
    const s64 min_spacing_expected = device_local_memory - 1_GiB;
    const s64 min_spacing_critical = device_local_memory - 512_MiB;
    const s64 mem_threshold = (std::min)(device_local_memory, TARGET_THRESHOLD);
    const s64 min_vacancy_expected = (6 * mem_threshold) / 10;
    const s64 min_vacancy_critical = (2 * mem_threshold) / 10;
    minimum_memory = static_cast<u64>(
        (std::max)((std::min)(device_local_memory - min_vacancy_expected, min_spacing_expected),
                 DEFAULT_EXPECTED_MEMORY));
    critical_memory = static_cast<u64>(
        (std::max)((std::min)(device_local_memory - min_vacancy_critical, min_spacing_critical),
                 DEFAULT_CRITICAL_MEMORY));
}

template <class P>
BufferCache<P>::~BufferCache() {
#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
    if constexpr (!P::IS_OPENGL) {
        // The deleted-buffer retirement queue only owns explicitly deleted
        // buffers. Resident slot buffers (and the older frame-age ring) are
        // still members destroyed immediately after this destructor body.
        // Drain the real GPU before those Vulkan allocations are released.
        // A failed GPU submit/device loss must never continue destructing
        // potentially in-flight VkBuffers: fail closed at process shutdown.
        try {
            runtime.Finish();
        } catch (...) {
            std::terminate();
        }
    }
#endif
}

template <class P>
void BufferCache<P>::RunGarbageCollector() {
    const bool aggressive_gc = total_used_memory >= critical_memory;
    const u64 ticks_to_destroy = aggressive_gc ? 60 : 120;
#ifdef PS5_NATIVE
    // Before a buffer reaches the GC age, subtracting from this unsigned
    // frame tick wraps to a huge LRU threshold. On startup/pressure bursts
    // that wrongly evicts young buffers and can force guest downloads.
    if (frame_tick < ticks_to_destroy) {
        return;
    }
#endif
#ifdef PS5_NATIVE
    if constexpr (USE_MEMORY_MAPS && !IS_OPENGL) {
        // Lichii batches GC readbacks rather than finishing the GPU once
        // per dirty eviction. Keep the existing LRU age and eviction count.
        constexpr u64 staging_budget = 16ULL * 1024 * 1024;
        constexpr size_t max_regions = 4096;
        std::array<BufferId, 64> candidates{};
        size_t candidate_count = 0;
        const size_t limit = aggressive_gc ? 64 : 32;
        lru_cache.ForEachItemBelow(frame_tick - ticks_to_destroy, [&](BufferId id) {
            if (candidate_count == limit) return true;
            candidates[candidate_count++] = id;
            return false;
        });
        struct Download {
            BufferId id;
            BufferCopy copy;
        };
        bool partial_readback_done = false;
        const auto download_batch = [&](std::span<const BufferId> ids) {
            boost::container::small_vector<Download, 16> downloads;
            u64 total = 0;
            bool oversized = false;
            std::optional<std::pair<BufferId, DAddr>> first_dirty;
            const auto plan = [&](BufferId id, DAddr begin, u64 length) {
                const auto& buffer = slot_buffers[id];
                // Plan without clearing GPU ownership. A staging allocation
                // failure must leave the original buffers readable.
                memory_tracker.ForEachDownloadRange(
                    begin, length, false,
                    [&](u64 start, u64 bytes) {
                        if (oversized) return;
                        gpu_modified_ranges.ForEachInRange(start, bytes,
                            [&](DAddr first, DAddr end) {
                                if (oversized) return;
                                if (!first_dirty) first_dirty.emplace(id, first);
                                const u64 size = end - first;
                                if (size > staging_budget ||
                                    downloads.size() == max_regions) {
                                    oversized = true;
                                    return;
                                }
                                const u64 aligned = (size + 63) & ~u64{63};
                                if (aligned > staging_budget - total) {
                                    oversized = true;
                                    return;
                                }
                                downloads.push_back({id, BufferCopy{
                                    .src_offset = first - buffer.CpuAddr(),
                                    .dst_offset = total,
                                    .size = size,
                                }});
                                total += aligned;
                            });
                    });
            };
            for (const BufferId id : ids) {
                if (id == inline_buffer_id) continue;
                const auto& buffer = slot_buffers[id];
                plan(id, buffer.CpuAddr(), buffer.SizeBytes());
                if (oversized) break;
            }

            // Large or fragmented owners used to bypass both planner caps.
            // Retire one bounded, whole-guest-page window per GC invocation.
            // Never delete a partially downloaded owner: later GC passes
            // plan from the remaining dirty ranges, not from stale cursors.
            std::optional<std::pair<DAddr, u64>> partial;
            if (oversized) {
                if (partial_readback_done || !first_dirty) return;
                partial_readback_done = true;
                const auto [id, dirty_addr] = *first_dirty;
                const auto& buffer = slot_buffers[id];
                constexpr u64 page = DEVICE_PAGESIZE;
                const DAddr begin = dirty_addr - dirty_addr % page;
                const DAddr end = buffer.CpuAddr() + buffer.SizeBytes();
                if (begin < buffer.CpuAddr() || begin >= end || end % page != 0) return;
                u64 length = (std::min)(staging_budget, end - begin);
                // Alignment padding and fragmentation may fill the staging
                // before the nominal byte budget. Shrink the window until
                // both existing limits fit, never split a tracked page.
                for (;;) {
                    downloads.clear();
                    total = 0;
                    oversized = false;
                    plan(id, begin, length);
                    if (!oversized) break;
                    if (length <= page) return;
                    length = (length / 2 / page) * page;
                }
                partial.emplace(begin, length);
            }
            if (total) {
                // Catch only allocation failure, before recording GPU copies.
                // A failed retirement is not a recoverable allocation error.
                std::optional<decltype(runtime.DownloadStagingBuffer(total))> staging;
                try {
                    staging.emplace(runtime.DownloadStagingBuffer(total));
                } catch (const std::bad_alloc&) {
                    return;
                }
                runtime.PreCopyBarrier();
                for (size_t first = 0; first < downloads.size();) {
                    const BufferId id = downloads[first].id;
                    auto& buffer = slot_buffers[id];
                    std::array<BufferCopy, 8> copies{};
                    size_t count = 0;
                    do {
                        auto copy = downloads[first++].copy;
                        copy.dst_offset += staging->offset;
                        buffer.MarkUsage(copy.src_offset, copy.size);
                        copies[count++] = copy;
                    } while (first < downloads.size() && count < copies.size() &&
                             downloads[first].id == id);
                    runtime.CopyBuffer(staging->buffer, buffer,
                        std::span<const BufferCopy>{copies.data(), count}, false);
                }
                runtime.PostCopyBarrier();
                runtime.Finish();
                // Keep the established pending CPU-write protection. Sample
                // after retirement so writes queued during the wait are visible.
                const auto cpu_written = PendingCpuWriteRanges();
                for (const auto& download : downloads) {
                    const auto& copy = download.copy;
                    const auto& buffer = slot_buffers[download.id];
                    WriteDownloadedMemory(cpu_written, buffer.CpuAddr() + copy.src_offset,
                        staging->mapped_span.data() + copy.dst_offset, copy.size);
                }
            }
            // Publish only the window that actually reached guest memory.
            const auto publish = [&](DAddr begin, u64 length) {
                memory_tracker.ForEachDownloadRangeAndClear(
                    begin, length, [&](u64 start, u64 bytes) {
                        ClearDownload(start, bytes);
                        gpu_modified_ranges.Subtract(start, bytes);
                    });
            };
            if (partial) {
                publish(partial->first, partial->second);
                return;
            }
            for (const BufferId id : ids) {
                if (id != inline_buffer_id) {
                    auto& buffer = slot_buffers[id];
                    publish(buffer.CpuAddr(), buffer.SizeBytes());
                }
                DeleteBuffer(id);
            }
        };
        // Bound the nominal batch by the owners' sizes; the planner above
        // independently caps the actual aligned readback size and region count.
        for (size_t first = 0; first < candidate_count;) {
            size_t end = first;
            u64 bytes = 0;
            do {
                const u64 size = slot_buffers[candidates[end]].SizeBytes();
                if (end != first && (bytes >= staging_budget ||
                                     size > staging_budget - bytes)) break;
                bytes += size;
                ++end;
            } while (end < candidate_count);
            download_batch(std::span<const BufferId>{candidates.data() + first, end - first});
            first = end;
        }
        return;
    }
#endif
    int num_iterations = aggressive_gc ? 64 : 32;
    const auto clean_up = [this, &num_iterations](BufferId buffer_id) {
        if (num_iterations == 0) {
            return true;
        }
        --num_iterations;
        if (buffer_id != inline_buffer_id) {
            auto& buffer = slot_buffers[buffer_id];
            DownloadBufferMemory(buffer);
        }
        DeleteBuffer(buffer_id);
        return false;
    };
    lru_cache.ForEachItemBelow(frame_tick - ticks_to_destroy, clean_up);
}


template <class P>
#ifdef PS5_NATIVE
void BufferCache<P>::TickFrame(std::optional<u64> externally_sampled_usage) {
#else
void BufferCache<P>::TickFrame() {
#endif
    // Homebrew console apps don't create or bind any channels, so this will be nullptr.
    if (!channel_state) {
#ifdef PS5_NATIVE
        // The final channel can disappear while native Vulkan buffers and
        // deferred staging remain alive. Advance the GPU lifetime scan and
        // retirement rings even without uniform-cache statistics.
        runtime.TickFrame(slot_buffers);
        ++frame_tick;
        delayed_destruction_ring.Tick();
        for (auto& buffer : async_buffers_death_ring) {
            runtime.FreeDeferredStagingBuffer(buffer);
        }
        async_buffers_death_ring.clear();
#endif
        return;
    }
    runtime.TickFrame(slot_buffers);

    // Calculate hits and shots and move hit bits to the right
    const u32 hits = std::reduce(channel_state->uniform_cache_hits.begin(),
                                 channel_state->uniform_cache_hits.end());
    const u32 shots = std::reduce(channel_state->uniform_cache_shots.begin(),
                                  channel_state->uniform_cache_shots.end());
    // History shifts overlap their source ranges. Copy from the back so
    // each previous interval is retained exactly once, even under -O2.
    std::copy_backward(channel_state->uniform_cache_hits.begin(),
                       channel_state->uniform_cache_hits.end() - 1,
                       channel_state->uniform_cache_hits.end());
    std::copy_backward(channel_state->uniform_cache_shots.begin(),
                       channel_state->uniform_cache_shots.end() - 1,
                       channel_state->uniform_cache_shots.end());
    channel_state->uniform_cache_hits[0] = 0;
    channel_state->uniform_cache_shots[0] = 0;

    const bool skip_preferred = hits * 256 < shots * 251;
    channel_state->uniform_buffer_skip_cache_size = skip_preferred ? DEFAULT_SKIP_CACHE_SIZE : 0;

    // If we can obtain the memory info, use it instead of the estimate.
    if (runtime.CanReportMemoryUsage()) {
#ifdef PS5_NATIVE
        // Memory-budget queries use the driver while the buffer cache mutex
        // is held. Under low pressure, probe on alternating frames; near
        // the GC watermark, preserve every-frame sampling and prompt reclaim.
        const bool near_gc_watermark =
            total_used_memory >= minimum_memory - minimum_memory / 3;
        if (near_gc_watermark || (frame_tick & 1u) == 0) {
            // The native Vulkan caller already sampled outside the cache
            // mutex. Other backends and changed frame conditions retain the
            // original in-lock fallback, so eviction thresholds stay exact.
            if (externally_sampled_usage) {
                total_used_memory = *externally_sampled_usage;
            } else {
                total_used_memory = runtime.GetDeviceMemoryUsage();
            }
        }
#else
        total_used_memory = runtime.GetDeviceMemoryUsage();
#endif
    }
    if (total_used_memory >= minimum_memory) {
        RunGarbageCollector();
    }
    ++frame_tick;
    delayed_destruction_ring.Tick();

    for (auto& buffer : async_buffers_death_ring) {
        runtime.FreeDeferredStagingBuffer(buffer);
    }
    async_buffers_death_ring.clear();
}

template <class P>
void BufferCache<P>::UnmapGPUMemory(size_t as_id, GPUVAddr gpu_addr, size_t size) {
    if constexpr (requires { runtime.BindMultiRangeStorageBuffer(u64{}, bool{}); }) {
        virtual_ranges.Unmap(as_id, gpu_addr, size);
    }
}

template <class P>
void BufferCache<P>::WriteMemory(DAddr device_addr, u64 size, bool keep_page_gpu_data) {
    const DAddr page_begin = Common::AlignDown(device_addr, DEVICE_PAGESIZE);
    const DAddr page_end = Common::AlignUp(device_addr + size, DEVICE_PAGESIZE);

    // Lichii 44bf47d: the written range is wholly inside these pages. If the
    // pages contain no GPU-written bytes, the exact range cannot contain any
    // either. Use the maintained IsRegionGpuModified/ForEachInRange API:
    // this pinned RangeSet has no upstream Intersects member. Keep the
    // single-query clean CPU-write fast path and b13c4c1 sibling preservation.
    // Only one page-wide GPU-ownership query is needed before the write.
    // Keep its result for GPU-written sibling bytes: a second page query is
    // necessary only after we actually removed an overlapping GPU-owned span.
    const bool page_has_gpu_writes = keep_page_gpu_data && page_end > page_begin &&
                                     IsRegionGpuModified(page_begin, page_end - page_begin);
    if (keep_page_gpu_data && !page_has_gpu_writes) {
        memory_tracker.MarkRegionAsCpuModified(device_addr, size);
        return;
    }

    const bool overlaps_cpu_write = IsRegionGpuModified(device_addr, size);
    if (overlaps_cpu_write) {
        ClearDownload(device_addr, size);
        gpu_modified_ranges.Subtract(device_addr, size);
    }

    // Upstream Lichii/Eglantine b13c4c1: the memory tracker owns whole pages.
    // A small CPU write therefore clears the tracker's GPU state for its page,
    // even when other bytes on that page are still newer on the GPU. Preserve
    // those sibling bytes before the page becomes CPU-owned, otherwise a later
    // upload can overwrite correct host-buffer data with the stale guest copy.
    if (page_has_gpu_writes &&
        (!overlaps_cpu_write || IsRegionGpuModified(page_begin, page_end - page_begin))) {
        DownloadMemory(page_begin, page_end - page_begin);
    }

    memory_tracker.MarkRegionAsCpuModified(device_addr, size);
}

template <class P>
void BufferCache<P>::CachedWriteMemory(DAddr device_addr, u64 size) {
    const bool is_dirty = IsRegionRegistered(device_addr, size);
    if (!is_dirty) {
        return;
    }
    DAddr aligned_start = Common::AlignDown(device_addr, DEVICE_PAGESIZE);
    DAddr aligned_end = Common::AlignUp(device_addr + size, DEVICE_PAGESIZE);
    if (!IsRegionGpuModified(aligned_start, aligned_end - aligned_start)) {
        // WriteMemory's clean-page branch does exactly this mark. Re-entering
        // it would scan the same GPU-modified ranges again under the buffer
        // cache mutex, even though this full-page query already proved that
        // no GPU-owned sibling bytes need a download.
        memory_tracker.MarkRegionAsCpuModified(device_addr, size);
        return;
    }

    // The inline cache owner still accepts a 32-bit byte count. Preserve
    // sibling GPU writes through the ordinary CPU-write path instead of
    // allocating a temporary and then narrowing a wider request.
    if (size > u64{~u32{0}}) {
        WriteMemory(device_addr, size);
        return;
    }
    tmp_buffer.resize_destructive(size);
    device_memory.ReadBlockUnsafe(device_addr, tmp_buffer.data(), size);

    if (!InlineMemoryImplementation(device_addr, static_cast<u32>(size), tmp_buffer)) {
        WriteMemory(device_addr, size);
    }
}

template <class P>
bool BufferCache<P>::OnCPUWrite(DAddr device_addr, u64 size) {
    const bool is_dirty = IsRegionRegistered(device_addr, size);
    if (!is_dirty) {
        return false;
    }
    if (memory_tracker.IsRegionGpuModified(device_addr, size)) {
        return true;
    }
    WriteMemory(device_addr, size);
    return false;
}

template <class P>
std::optional<VideoCore::RasterizerDownloadArea> BufferCache<P>::GetFlushArea(DAddr device_addr,
                                                                              u64 size) {
    std::optional<VideoCore::RasterizerDownloadArea> area{};
    area.emplace();
    DAddr device_addr_start_aligned = Common::AlignDown(device_addr, Core::DEVICE_PAGESIZE);
    DAddr device_addr_end_aligned = Common::AlignUp(device_addr + size, Core::DEVICE_PAGESIZE);
    area->start_address = device_addr_start_aligned;
    area->end_address = device_addr_end_aligned;
    if (memory_tracker.IsRegionPreflushable(device_addr, size)) {
        area->preemtive = true;
        return area;
    };
    area->preemtive = !IsRegionGpuModified(device_addr_start_aligned,
                                           device_addr_end_aligned - device_addr_start_aligned);
    memory_tracker.MarkRegionAsPreflushable(device_addr_start_aligned,
                                            device_addr_end_aligned - device_addr_start_aligned);
    return area;
}

template <class P>
void BufferCache<P>::DownloadMemory(DAddr device_addr, u64 size) {
    // The cache page table covers 16 GiB of guest physical memory.
    constexpr DAddr address_limit = DAddr{1} << 34;
    if (!size || device_addr >= address_limit || size > address_limit - device_addr) {
        return;
    }
    const DAddr end_addr = device_addr + size;
    ForEachBufferInRange(device_addr, size, [&](BufferId, Buffer& buffer) {
        // The memory tracker is shared across buffers. Never clear or copy
        // another buffer's GPU-written pages using this buffer's offsets.
        // Match Lichii's per-owner intersection before the destructive readback.
        const DAddr start = (std::max)(device_addr, buffer.CpuAddr());
        const DAddr end = (std::min)(end_addr, buffer.CpuAddr() + buffer.SizeBytes());
        if (start < end) {
            DownloadBufferMemory(buffer, start, end - start);
        }
    });
}

template <class P>
void BufferCache<P>::ClearDownload(DAddr device_addr, u64 size) {
    for (auto& pending : pending_downloads) {
        pending.ranges.Subtract(device_addr, size);
    }
    uncommitted_gpu_modified_ranges.Subtract(device_addr, size);
    for (auto& interval_set : committed_gpu_modified_ranges) {
        interval_set.Subtract(device_addr, size);
    }
}

template <class P>
bool BufferCache<P>::DMACopy(
    GPUVAddr src_address, GPUVAddr dest_address, u64 amount, bool* gpu_written,
    boost::container::small_vector<std::pair<DAddr, size_t>, 4>* gpu_written_dest) {
    if (gpu_written_dest) {
        gpu_written_dest->clear();
    }
    // FindBuffer and SynchronizeBuffer accept u32 byte spans. Never truncate
    // a wider DMA request: the caller can take its ordinary software path.
    // Reject empty copies before dirty-range bookkeeping as well.
    if (amount == 0 || amount > static_cast<u64>(~u32{0})) {
        return false;
    }
    // Both buffers are subsequently addressed as single CPU intervals.
    // Sparse or aliased GMMU pages can map adjacent GPU addresses to
    // disjoint physical memory: their DMA must use MaxwellDMA's page-aware
    // guest-memory fallback instead of this contiguous Vulkan copy.
    // The cheap one-page case avoids a full PTE walk in the common path.
    const bool source_contiguous =
        gpu_memory->IsGranularRange(src_address, amount) ||
        gpu_memory->IsContinuousRange(src_address, amount);
    const bool dest_contiguous =
        gpu_memory->IsGranularRange(dest_address, amount) ||
        gpu_memory->IsContinuousRange(dest_address, amount);
    if (!source_contiguous || !dest_contiguous) {
        return false;
    }
    const std::optional<DAddr> cpu_src_address = gpu_memory->GpuToCpuAddress(src_address);
    const std::optional<DAddr> cpu_dest_address = gpu_memory->GpuToCpuAddress(dest_address);
    if (!cpu_src_address || !cpu_dest_address) {
        return false;
    }
    // vkCmdCopyBuffer forbids overlapping source and destination DEVICE
    // memory (VUID-vkCmdCopyBuffer-pRegions-00117). Distinct GMMU virtual
    // addresses can alias one physical allocation, and different VkBuffer
    // handles do not make those overlapping memory accesses legal.
    // Reject BEFORE dirty-range bookkeeping, ClearDownload, or GPU commands:
    // MaxwellDMA will read the authoritative source and snapshot the alias.
    // Compare distances rather than forming a potentially overflowing end.
    const DAddr source = *cpu_src_address;
    const DAddr destination = *cpu_dest_address;
    // Both endpoints must be admissible independently. A registered
    // destination does not make an invalid source safe (or vice versa).
    // FindBuffer returns the null owner for such physical intervals.
    const u64 physical_limit = u64{page_table.size()} << CACHING_PAGEBITS;
    const auto valid_physical_span = [physical_limit, amount](DAddr addr) {
        return addr != 0 && addr < physical_limit && amount <= physical_limit - addr;
    };
    if (!valid_physical_span(source) || !valid_physical_span(destination)) {
        return false;
    }
    if ((source <= destination && destination - source < amount) ||
        (destination < source && source - destination < amount)) {
        return false;
    }
    const bool source_dirty = IsRegionRegistered(*cpu_src_address, amount);
    const bool dest_dirty = IsRegionRegistered(*cpu_dest_address, amount);
    if (!source_dirty && !dest_dirty) {
        return false;
    }

    BufferId buffer_a;
    BufferId buffer_b;
    do {
        channel_state->has_deleted_buffers = false;
        buffer_a = FindBuffer(*cpu_src_address, static_cast<u32>(amount), false);
        buffer_b = FindBuffer(*cpu_dest_address, static_cast<u32>(amount), false);
    } while (channel_state->has_deleted_buffers);
    if (buffer_a == NULL_BUFFER_ID || buffer_b == NULL_BUFFER_ID) {
        return false;
    }
    auto& src_buffer = slot_buffers[buffer_a];
    auto& dest_buffer = slot_buffers[buffer_b];
    // Owner resolution may merge allocations. Validate the final owners
    // and the current u32 offset ABI before retiring any destination bytes.
    if (!src_buffer.Handle() || !dest_buffer.Handle() ||
        !src_buffer.IsInBounds(source, amount) || !dest_buffer.IsInBounds(destination, amount) ||
        source - src_buffer.CpuAddr() > u64{~u32{0}} ||
        destination - dest_buffer.CpuAddr() > u64{~u32{0}}) {
        return false;
    }
    ClearDownload(*cpu_dest_address, amount);
    SynchronizeBuffer(src_buffer, *cpu_src_address, static_cast<u32>(amount));
    SynchronizeBuffer(dest_buffer, *cpu_dest_address, static_cast<u32>(amount));
    std::array copies{BufferCopy{
        .src_offset = src_buffer.Offset(*cpu_src_address),
        .dst_offset = dest_buffer.Offset(*cpu_dest_address),
        .size = amount,
    }};

    boost::container::small_vector<std::pair<DAddr, size_t>, 4> tmp_intervals;
    auto mirror = [&](DAddr base_address, DAddr base_address_end) {
        const u64 size = base_address_end - base_address;
        const DAddr diff = base_address - *cpu_src_address;
        const DAddr new_base_address = *cpu_dest_address + diff;
        tmp_intervals.push_back({new_base_address, size});
        uncommitted_gpu_modified_ranges.Add(new_base_address, size);
    };
    gpu_modified_ranges.ForEachInRange(*cpu_src_address, amount, mirror);
    // This subtraction in this order is important for overlapping copies.
    gpu_modified_ranges.Subtract(*cpu_dest_address, amount);
    const bool has_new_downloads = tmp_intervals.size() != 0;
    if (gpu_written) {
        *gpu_written = has_new_downloads;
    }
    if (gpu_written_dest) {
        *gpu_written_dest = tmp_intervals;
    }
    for (const auto& pair : tmp_intervals) {
        gpu_modified_ranges.Add(pair.first, pair.second);
    }
    const auto& copy = copies[0];
    src_buffer.MarkUsage(copy.src_offset, copy.size);
    dest_buffer.MarkUsage(copy.dst_offset, copy.size);
    runtime.CopyBuffer(dest_buffer, src_buffer, copies, true);
    if (has_new_downloads) {
        memory_tracker.MarkRegionAsGpuModified(*cpu_dest_address, amount);
        const bool should_sync = Settings::IsGPUFenceBehaviorBalanced() || Settings::IsGPUFenceBehaviorAccurate();
        if (should_sync) {
            runtime.Finish();
        }
    }

    Tegra::Memory::DeviceGuestMemoryScoped<u8, Tegra::Memory::GuestMemoryFlags::UnsafeReadWrite>
        tmp(device_memory, *cpu_src_address, amount, &tmp_buffer);
    tmp.SetAddressAndSize(*cpu_dest_address, amount);
    return true;
}

template <class P>
bool BufferCache<P>::DMAClear(GPUVAddr dst_address, u64 amount, u32 value) {
    // FindBuffer accepts a u32 byte span; never truncate or issue an empty fill.
    if (amount == 0 || amount > static_cast<u64>(~u32{0}) / sizeof(u32)) {
        return false;
    }
    // The DMA amount counts u32 values; registration is measured in bytes.
    const size_t size = amount * sizeof(u32);
    // As with DMACopy, a GPU-virtual clear cannot be represented by one
    // physically contiguous cached buffer across noncontiguous guest pages.
    // MaxwellDMA always writes the CPU guest bytes after this acceleration.
    if (!gpu_memory->IsGranularRange(dst_address, size) &&
        !gpu_memory->IsContinuousRange(dst_address, size)) {
        return false;
    }
    const std::optional<DAddr> cpu_dst_address = gpu_memory->GpuToCpuAddress(dst_address);
    if (!cpu_dst_address || *cpu_dst_address == 0) {
        return false;
    }
    const bool dest_dirty = IsRegionRegistered(*cpu_dst_address, size);
    if (!dest_dirty) {
        return false;
    }

    const BufferId buffer = FindBuffer(*cpu_dst_address, static_cast<u32>(size), false);
    if (buffer == NULL_BUFFER_ID) {
        return false;
    }
    Buffer& dest_buffer = slot_buffers[buffer];
    // vkCmdFillBuffer requires a word-aligned offset. GL's u32 fill
    // has the same granularity. Preserve dirty ownership on refusal.
    if (!dest_buffer.Handle() || !dest_buffer.IsInBounds(*cpu_dst_address, size) ||
        *cpu_dst_address - dest_buffer.CpuAddr() > u64{~u32{0}} ||
        dest_buffer.Offset(*cpu_dst_address) % sizeof(u32) != 0) {
        return false;
    }
    ClearDownload(*cpu_dst_address, size);
    gpu_modified_ranges.Subtract(*cpu_dst_address, size);
    // Lichii maintained DMAClear: land any pending CPU data before a
    // partial GPU fill, so its neighbouring bytes survive the next read.
    SynchronizeBuffer(dest_buffer, *cpu_dst_address, static_cast<u32>(size));
    const u32 offset = dest_buffer.Offset(*cpu_dst_address);
    runtime.ClearBuffer(dest_buffer, offset, size, value);
    dest_buffer.MarkUsage(offset, size);
    return true;
}

template <class P>
std::pair<typename P::Buffer*, u64> BufferCache<P>::ObtainBuffer(GPUVAddr gpu_addr, u32 size,
                                                                 ObtainBufferSynchronize sync_info,
                                                                 ObtainBufferOperation post_op) {
    // This API exposes one physical owner. A valid first PTE is insufficient
    // for a fragmented or partially unmapped GPU span.
    if (!gpu_memory || size == 0 ||
        (!gpu_memory->IsGranularRange(gpu_addr, size) &&
         !gpu_memory->IsContinuousRange(gpu_addr, size))) {
        return {&slot_buffers[NULL_BUFFER_ID], 0};
    }
    const std::optional<DAddr> device_addr = gpu_memory->GpuToCpuAddress(gpu_addr);
    if (!device_addr) {
        return {&slot_buffers[NULL_BUFFER_ID], 0};
    }
    return ObtainCPUBuffer(*device_addr, size, sync_info, post_op);
}

template <class P>
std::pair<typename P::Buffer*, u64> BufferCache<P>::ObtainCPUBuffer(
    DAddr device_addr, u32 size, ObtainBufferSynchronize sync_info, ObtainBufferOperation post_op) {
    const BufferId buffer_id = FindBuffer(device_addr, size, false);
    // Match ObtainBuffer's unmapped-address contract. A failed physical lookup
    // must not synchronize the null owner, mutate dirty ranges or expose a
    // truncated nonzero offset to the caller.
    if (buffer_id == NULL_BUFFER_ID) {
        return {&slot_buffers[NULL_BUFFER_ID], 0};
    }
    Buffer& buffer = slot_buffers[buffer_id];
    // Acquisition preserves the full offset; allocation still enforces
    // the legacy geometry binding limit in CreateBuffer.
    if (size == 0 || !buffer.IsInBounds(device_addr, size)) {
        return {&slot_buffers[NULL_BUFFER_ID], 0};
    }

    // synchronize op
    switch (sync_info) {
    case ObtainBufferSynchronize::FullSynchronize:
        SynchronizeBuffer(buffer, device_addr, size);
        break;
    default:
        break;
    }

    switch (post_op) {
    case ObtainBufferOperation::MarkAsWritten:
        MarkWrittenBuffer(buffer_id, device_addr, size);
        break;
    case ObtainBufferOperation::DiscardWrite: {
        ClearDownload(device_addr, size);
        gpu_modified_ranges.Subtract(device_addr, size);
        break;
    }
    default:
        break;
    }

    return {&buffer, device_addr - buffer.CpuAddr()};
}

template <class P>
bool BufferCache<P>::MarkObtainedBufferWritten(GPUVAddr gpu_addr, u32 size,
                                               const Buffer& expected, u64 offset) {
    // Caller holds the buffer-cache lock from acquisition through submission.
    // Do not allocate a new owner or publish a rejected transfer.
    if (!gpu_memory || size == 0 ||
        (!gpu_memory->IsGranularRange(gpu_addr, size) &&
         !gpu_memory->IsContinuousRange(gpu_addr, size))) {
        return false;
    }
    const auto device_addr = gpu_memory->GpuToCpuAddress(gpu_addr);
    if (!device_addr || *device_addr == 0 || size == 0) {
        return false;
    }
    const u64 page = *device_addr >> CACHING_PAGEBITS;
    if (page >= page_table.size()) {
        return false;
    }
    const BufferId id = page_table[page];
    if (id == NULL_BUFFER_ID || &slot_buffers[id] != &expected ||
        !expected.Handle() || !expected.IsInBounds(*device_addr, size) ||
        *device_addr - expected.CpuAddr() != offset) {
        return false;
    }
    MarkWrittenBuffer(id, *device_addr, size);
    return true;
}

template <class P>
void BufferCache<P>::BindGraphicsUniformBuffer(size_t stage, u32 index, GPUVAddr gpu_addr,
                                               u32 size) {
    const std::optional<DAddr> device_addr = gpu_memory->GpuToCpuAddress(gpu_addr);
    if (!device_addr) {
        // An unmapped cbuf is not a valid CPU-backed GPU buffer. Retire any
        // previous slot binding instead of dereferencing an empty optional.
        channel_state->uniform_buffers[stage][index] = NULL_BINDING;
        return;
    }
    const Binding binding{
        .device_addr = *device_addr,
        .size = size,
        .buffer_id = BufferId{},
    };
    channel_state->uniform_buffers[stage][index] = binding;
}

template <class P>
void BufferCache<P>::DisableGraphicsUniformBuffer(size_t stage, u32 index) {
    channel_state->uniform_buffers[stage][index] = NULL_BINDING;
}

template <class P>
bool BufferCache<P>::UpdateGraphicsBuffers(bool is_indexed) {
    span_admission_failed = false;
    prepared_indirect_gpu_valid = false;
    do {
        channel_state->has_deleted_buffers = false;
        DoUpdateGraphicsBuffers(is_indexed);
    } while (channel_state->has_deleted_buffers);
    if (is_indexed && !ValidateIndexBinding()) {
        span_admission_failed = true;
    }
    // Validate the final command/count owners after allocation retries, before
    // geometry or descriptor binding can publish writes for a rejected draw.
    if (current_draw_indirect) {
        const Binding& indirect = channel_state->indirect_buffer_binding;
        const bool has_gather = indirect.segment_count >= 2 &&
            indirect.segment_first <= graphics_segments.size() &&
            indirect.segment_count <= graphics_segments.size() - indirect.segment_first;
        if ((!has_gather && !GetDrawIndirectBuffer().first) ||
            (current_draw_indirect->include_count && !GetDrawIndirectCount().first)) {
            span_admission_failed = true;
        }
    }
    if (span_admission_failed) {
        // Update may have consumed geometry dirty bits. The rejected draw
        // must not leave the next draw using an incomplete host binding.
        auto& flags = maxwell3d->dirty.flags;
        flags[Dirty::IndexBuffer] = true;
        flags[Dirty::VertexBuffers] = true;
        for (u32 index = 0; index < NUM_VERTEX_BUFFERS; ++index) {
            flags[Dirty::VertexBuffer0 + index] = true;
        }
        return false;
    }
    return true;
}

template <class P>
bool BufferCache<P>::UpdateComputeBuffers() {
    span_admission_failed = false;
    do {
        channel_state->has_deleted_buffers = false;
        DoUpdateComputeBuffers();
    } while (channel_state->has_deleted_buffers);
    return !span_admission_failed;
}

template <class P>
void BufferCache<P>::BindHostGeometryBuffers(bool is_indexed) {
    if (is_indexed) {
        BindHostIndexBuffer();
    } else if constexpr (!HAS_FULL_INDEX_AND_PRIMITIVE_SUPPORT) {
        const auto& draw_state = maxwell3d->draw_manager.draw_state;
        if (draw_state.topology == Maxwell::PrimitiveTopology::Quads ||
            draw_state.topology == Maxwell::PrimitiveTopology::QuadStrip) {
            runtime.BindQuadIndexBuffer(draw_state.topology, draw_state.vertex_buffer.first,
                                        draw_state.vertex_buffer.count);
        }
    }
    // A failed GPU gather has no valid geometry handle. Do not synchronize
    // other streams or publish transform-feedback/indirect side effects for
    // a draw that the pipeline will refuse.
    if (span_admission_failed) {
        return;
    }
    BindHostVertexBuffers();
    if (span_admission_failed) {
        return;
    }
    BindHostTransformFeedbackBuffers();
    if (span_admission_failed) {
        return;
    }
    if (current_draw_indirect) {
        BindHostDrawIndirectBuffers();
    }
}

template <class P>
void BufferCache<P>::BindHostStageBuffers(size_t stage) {
    BindHostGraphicsUniformBuffers(stage);
    BindHostGraphicsStorageBuffers(stage);
    if (!span_admission_failed) {
        BindHostGraphicsTextureBuffers(stage);
    }
}

template <class P>
void BufferCache<P>::BindHostComputeBuffers() {
    BindHostComputeUniformBuffers();
    BindHostComputeStorageBuffers();
    if (!span_admission_failed) {
        BindHostComputeTextureBuffers();
    }
    if (any_buffer_uploaded) {
        runtime.PostCopyBarrier();
        any_buffer_uploaded = false;
    }
}

template <class P>
void BufferCache<P>::SetUniformBuffersState(const std::array<u32, NUM_STAGES>& mask,
                                            const UniformBufferSizes* sizes) {
    if (channel_state->enabled_uniform_buffer_masks != mask) {
        channel_state->fast_bound_uniform_buffers.fill(0);
        if constexpr (HAS_PERSISTENT_UNIFORM_BUFFER_BINDINGS) {
            channel_state->dirty_uniform_buffers.fill(~u32{0});
            channel_state->uniform_buffer_binding_sizes.fill({});
        }
        // A repeat pipeline already has the mask: avoid rewriting all stage
        // entries on every draw while the buffer/texture cache locks are held.
        channel_state->enabled_uniform_buffer_masks = mask;
    }
    // Equal enabled masks do not imply equal uniform sizes across pipelines.
    channel_state->uniform_buffer_sizes = sizes;
}

template <class P>
void BufferCache<P>::SetComputeUniformBufferState(u32 mask,
                                                  const ComputeUniformBufferSizes* sizes) {
    channel_state->enabled_compute_uniform_buffer_mask = mask;
    channel_state->compute_uniform_buffer_sizes = sizes;
}

template <class P>
void BufferCache<P>::UnbindGraphicsStorageBuffers(size_t stage) {
    if constexpr (requires { runtime.ShouldLimitDynamicStorageBuffers(); }) {
        if (runtime.ShouldLimitDynamicStorageBuffers()) {
            channel_state->total_graphics_storage_buffers -=
                static_cast<u32>(std::popcount(channel_state->enabled_storage_buffers[stage]));
        }
    }
    channel_state->enabled_storage_buffers[stage] = 0;
    channel_state->written_storage_buffers[stage] = 0;
}

template <class P>
bool BufferCache<P>::BindGraphicsStorageBuffer(size_t stage, size_t ssbo_index, u32 cbuf_index,
                                               u32 cbuf_offset, bool is_written,
                                               bool nvn_sized) {
    // Reject excess shader slots before shifting a u64 mask or indexing the
    // per-stage storage array. Compute bindings already enforce this limit.
    if (stage >= NUM_STAGES || ssbo_index >= NUM_STORAGE_BUFFERS ||
        cbuf_index >= maxwell3d->state.shader_stages[stage].const_buffers.size()) [[unlikely]] {
        LOG_ERROR(HW_GPU, "Graphics SSBO stage={} slot={} cbuf={} exceeds supported slots",
                  stage, ssbo_index, cbuf_index);
        return false;
    }
    const bool already_enabled =
        ((channel_state->enabled_storage_buffers[stage] >> ssbo_index) & 1U) != 0;
    if constexpr (requires { runtime.ShouldLimitDynamicStorageBuffers(); }) {
        if (runtime.ShouldLimitDynamicStorageBuffers() && !already_enabled) {
            const u32 max_bindings = runtime.GetMaxDynamicStorageBuffers();
            if (channel_state->total_graphics_storage_buffers >= max_bindings) {
                LOG_WARNING(HW_GPU,
                            "Skipping graphics storage buffer {} due to driver limit {}",
                            ssbo_index, max_bindings);
                return false;
            }
        }
    }
    channel_state->enabled_storage_buffers[stage] |= u64{1} << ssbo_index;
    channel_state->written_storage_buffers[stage] |= u64{is_written ? 1U : 0U} << ssbo_index;
    if constexpr (requires { runtime.ShouldLimitDynamicStorageBuffers(); }) {
        if (runtime.ShouldLimitDynamicStorageBuffers() && !already_enabled) {
            ++channel_state->total_graphics_storage_buffers;
        }
    }

    const auto& cbufs = maxwell3d->state.shader_stages[stage];
    const auto& cbuf = cbufs.const_buffers[cbuf_index];
    // Native banks 24..31 are lowered into unbound bank 17. Their SSBO
    // pointer/size words live in the 2-KiB register tables, not at a guest
    // GMMU address. Keep real bank-17 CBUF ownership authoritative.
    const bool root_alias = NativeRootTableAlias(cbuf_index, cbuf.enabled);
    auto& binding = channel_state->storage_buffers[stage][ssbo_index];
    if (!cbuf.enabled && !root_alias) {
        binding = NULL_BINDING;
        channel_state->written_storage_buffers[stage] &= ~(u64{1} << ssbo_index);
        return false;
    }
    if (root_alias) {
        const auto descriptor =
            NativeRootTableStorageWords(maxwell3d->root_tables, cbuf_offset);
        if (!descriptor) {
            binding = NULL_BINDING;
            channel_state->written_storage_buffers[stage] &= ~(u64{1} << ssbo_index);
            return false;
        }
        // A root-table pointer is native/bare: a neighboring size can extend
        // its safe mapping reach, never truncate it to an unrelated small
        // value. StorageBufferBinding still validates VA, mapping and writability.
        binding = StorageBufferBinding(0, cbuf_index, is_written,
            descriptor->has_size_word, true,
            std::optional<u64>{descriptor->address},
            descriptor->has_size_word ? std::optional<u64>{descriptor->size}
                                      : std::nullopt);
    } else {
        const u32 available = cbuf_offset <= cbuf.size ? cbuf.size - cbuf_offset : 0;
        const bool has_size_word = available >= 2 * sizeof(u64);
        if (available < sizeof(u64) ||
            !IsValidSsboDescriptorAddress(cbuf.address, cbuf_offset,
                                          has_size_word ? 16 : 8) ||
            !gpu_memory->IsFullyMappedRange(cbuf.address + cbuf_offset,
                                            has_size_word ? 16 : 8)) {
            binding = NULL_BINDING;
            channel_state->written_storage_buffers[stage] &= ~(u64{1} << ssbo_index);
            return false;
        }
        const GPUVAddr ssbo_addr = cbuf.address + cbuf_offset;
        binding = StorageBufferBinding(ssbo_addr, cbuf_index, is_written, has_size_word,
                                       nvn_sized);
    }
    if (binding.size == 0) {
        // Keep the descriptor position, but an absent resource cannot be written.
        channel_state->written_storage_buffers[stage] &= ~(u64{1} << ssbo_index);
    }
    return binding.buffer_id != NULL_BUFFER_ID;
}

template <class P>
void BufferCache<P>::UnbindGraphicsTextureBuffers(size_t stage) {
    channel_state->enabled_texture_buffers[stage] = 0;
    channel_state->written_texture_buffers[stage] = 0;
    channel_state->image_texture_buffers[stage] = 0;
}

template <class P>
void BufferCache<P>::BindGraphicsTextureBuffer(size_t stage, size_t tbo_index, GPUVAddr gpu_addr,
                                               u32 size, PixelFormat format, bool is_written,
                                               bool is_image) {
    // A malformed descriptor array must not shift by >=32 or overwrite an
    // adjacent stage's texture binding. Compute already guards its slots.
    if (stage >= NUM_STAGES || tbo_index >= NUM_TEXTURE_BUFFERS) [[unlikely]] {
        LOG_ERROR(HW_GPU, "Graphics texture buffer stage={} index={} exceeds supported slots",
                  stage, tbo_index);
        return;
    }
    channel_state->enabled_texture_buffers[stage] |= 1U << tbo_index;
    channel_state->written_texture_buffers[stage] |= (is_written ? 1U : 0U) << tbo_index;
    if constexpr (SEPARATE_IMAGE_BUFFERS_BINDINGS) {
        channel_state->image_texture_buffers[stage] |= (is_image ? 1U : 0U) << tbo_index;
    }
    channel_state->texture_buffers[stage][tbo_index] =
        GetTextureBufferBinding(gpu_addr, size, format);
}

template <class P>
void BufferCache<P>::UnbindComputeStorageBuffers() {
    if constexpr (requires { runtime.ShouldLimitDynamicStorageBuffers(); }) {
        if (runtime.ShouldLimitDynamicStorageBuffers()) {
            channel_state->total_compute_storage_buffers -=
                static_cast<u32>(std::popcount(channel_state->enabled_compute_storage_buffers));
        }
    }
    channel_state->enabled_compute_storage_buffers = 0;
    channel_state->written_compute_storage_buffers = 0;
    channel_state->image_compute_texture_buffers = 0;
}

template <class P>
void BufferCache<P>::BindComputeStorageBuffer(size_t ssbo_index, u32 cbuf_index, u32 cbuf_offset,
                                              bool is_written) {
    if (ssbo_index >= channel_state->compute_storage_buffers.size() ||
        cbuf_index >= kepler_compute->launch_description.const_buffer_config.size()) [[unlikely]] {
        LOG_ERROR(HW_GPU, "Compute SSBO slot={} cbuf={} exceeds supported slots",
                  ssbo_index, cbuf_index);
        return;
    }
    const bool already_enabled =
        ((channel_state->enabled_compute_storage_buffers >> ssbo_index) & 1U) != 0;
    if constexpr (requires { runtime.ShouldLimitDynamicStorageBuffers(); }) {
        if (runtime.ShouldLimitDynamicStorageBuffers() && !already_enabled) {
            const u32 max_bindings = runtime.GetMaxDynamicStorageBuffers();
            if (channel_state->total_compute_storage_buffers >= max_bindings) {
                LOG_WARNING(HW_GPU,
                            "Skipping compute storage buffer {} due to driver limit {}",
                            ssbo_index, max_bindings);
                return;
            }
        }
    }
    channel_state->enabled_compute_storage_buffers |= u64{1} << ssbo_index;
    channel_state->written_compute_storage_buffers |= u64{is_written ? 1U : 0U} << ssbo_index;
    if constexpr (requires { runtime.ShouldLimitDynamicStorageBuffers(); }) {
        if (runtime.ShouldLimitDynamicStorageBuffers() && !already_enabled) {
            ++channel_state->total_compute_storage_buffers;
        }
    }

    const auto& launch_desc = kepler_compute->launch_description;
    if (((launch_desc.const_buffer_enable_mask >> cbuf_index) & 1) == 0) {
        // Preserve the logical descriptor position, but never reuse a buffer
        // left from an earlier dispatch when this launch disables its CBUF.
        channel_state->compute_storage_buffers[ssbo_index] = NULL_BINDING;
        channel_state->written_compute_storage_buffers &= ~(u64{1} << ssbo_index);
        LOG_WARNING(HW_GPU, "Skipped binding SSBO: cbuf index {} is not enabled", cbuf_index);
        return;
    }
    ASSERT(((launch_desc.const_buffer_enable_mask >> cbuf_index) & 1) != 0);

    const auto& cbufs = launch_desc.const_buffer_config;
    auto& binding = channel_state->compute_storage_buffers[ssbo_index];
    const auto& cbuf = cbufs[cbuf_index];
    const GPUVAddr cbuf_addr = cbuf.Address();
    const u32 available = cbuf_offset <= cbuf.size ? cbuf.size - cbuf_offset : 0;
    const bool has_size_word = available >= 2 * sizeof(u64);
    if (available < sizeof(u64) ||
        !IsValidSsboDescriptorAddress(cbuf_addr, cbuf_offset,
                                      has_size_word ? 16 : 8) ||
        !gpu_memory->IsFullyMappedRange(cbuf_addr + cbuf_offset,
                                        has_size_word ? 16 : 8)) {
        binding = NULL_BINDING;
        channel_state->written_compute_storage_buffers &= ~(u64{1} << ssbo_index);
        return;
    }
    const GPUVAddr ssbo_addr = cbuf_addr + cbuf_offset;
    binding = StorageBufferBinding(ssbo_addr, cbuf_index, is_written, has_size_word);
    if (binding.size == 0) {
        // Do not publish a write tick or dirty range for a null storage binding.
        channel_state->written_compute_storage_buffers &= ~(u64{1} << ssbo_index);
    }
}

template <class P>
void BufferCache<P>::UnbindComputeTextureBuffers() {
    channel_state->enabled_compute_texture_buffers = 0;
    channel_state->written_compute_texture_buffers = 0;
    channel_state->image_compute_texture_buffers = 0;
}

template <class P>
void BufferCache<P>::BindComputeTextureBuffer(size_t tbo_index, GPUVAddr gpu_addr, u32 size,
                                              PixelFormat format, bool is_written, bool is_image) {
    if (tbo_index >= channel_state->compute_texture_buffers.size()) [[unlikely]] {
        LOG_ERROR(HW_GPU, "Texture buffer index {} exceeds maximum texture buffer count",
                  tbo_index);
        return;
    }
    channel_state->enabled_compute_texture_buffers |= 1U << tbo_index;
    channel_state->written_compute_texture_buffers |= (is_written ? 1U : 0U) << tbo_index;
    if constexpr (SEPARATE_IMAGE_BUFFERS_BINDINGS) {
        channel_state->image_compute_texture_buffers |= (is_image ? 1U : 0U) << tbo_index;
    }
    channel_state->compute_texture_buffers[tbo_index] =
        GetTextureBufferBinding(gpu_addr, size, format);
}

template <class P>
void BufferCache<P>::FlushCachedWrites() {
    memory_tracker.FlushCachedWrites();
}

template <class P>
bool BufferCache<P>::HasUncommittedFlushes() const noexcept {
    return !uncommitted_gpu_modified_ranges.Empty() || !committed_gpu_modified_ranges.empty();
}

template <class P>
void BufferCache<P>::AccumulateFlushes() {
    if (uncommitted_gpu_modified_ranges.Empty()) {
        return;
    }
    committed_gpu_modified_ranges.emplace_back(std::move(uncommitted_gpu_modified_ranges));
}

template <class P>
bool BufferCache<P>::ShouldWaitAsyncFlushes() const noexcept {
    return (!async_buffers.empty() && async_buffers.front().has_value());
}

template <class P>
void BufferCache<P>::CommitAsyncFlushesHigh() {
    AccumulateFlushes();

    if (committed_gpu_modified_ranges.empty()) {
        async_buffers.emplace_back(std::optional<Async_Buffer>{});
        return;
    }

    auto it = committed_gpu_modified_ranges.begin();
    while (it != committed_gpu_modified_ranges.end()) {
        auto& current_intervals = *it;
        auto next_it = std::next(it);
        while (next_it != committed_gpu_modified_ranges.end()) {
            next_it->ForEach([&current_intervals](DAddr start, DAddr end) {
                current_intervals.Subtract(start, end - start);
            });
            next_it++;
        }
        it++;
    }

    boost::container::small_vector<std::pair<BufferCopy, BufferId>, 16> downloads;
    u64 total_size_bytes = 0;
    for (const Common::RangeSet<DAddr>& range_set : committed_gpu_modified_ranges) {
        range_set.ForEach([&](DAddr interval_lower, DAddr interval_upper) {
            const std::size_t size = interval_upper - interval_lower;
            const DAddr device_addr = interval_lower;
            ForEachBufferInRange(device_addr, size, [&](BufferId buffer_id, Buffer& buffer) {
                const DAddr buffer_start = buffer.CpuAddr();
                const DAddr buffer_end = buffer_start + buffer.SizeBytes();
                const DAddr new_start = (std::max)(buffer_start, device_addr);
                const DAddr new_end = (std::min)(buffer_end, device_addr + size);
                if (new_start >= new_end) {
                    return;
                }
                memory_tracker.ForEachDownloadRange(
                    new_start, new_end - new_start, false,
                    [&](u64 device_addr_out, u64 range_size) {
                        const DAddr buffer_addr = buffer.CpuAddr();
                        const auto add_download = [&](DAddr start, DAddr end) {
                            const u64 new_offset = start - buffer_addr;
                            const u64 new_size = end - start;
                            downloads.push_back({
                                BufferCopy{
                                    .src_offset = new_offset,
                                    .dst_offset = total_size_bytes,
                                    .size = new_size,
                                },
                                buffer_id,
                            });
                            // Align up to avoid cache conflicts
                            constexpr u64 align = 64ULL;
                            constexpr u64 mask = ~(align - 1ULL);
                            total_size_bytes += (new_size + align - 1) & mask;
                        };

                        // The tracker enumerates whole dirty pages, not the
                        // exact bytes committed to this fence. Intersect both
                        // ownership domains before allocating staging: otherwise
                        // N disjoint writes in one page copy each other N times.
                        const DAddr first = (std::max)(new_start, device_addr_out);
                        const DAddr last = (std::min)(new_end, device_addr_out + range_size);
                        if (first < last) {
                            gpu_modified_ranges.ForEachInRange(first, last - first, add_download);
                        }
                    });
            });
        });
    }
    if (downloads.empty()) {
        async_buffers.emplace_back(std::optional<Async_Buffer>{});
        committed_gpu_modified_ranges.clear();
        return;
    }

    // Reserve all per-fence metadata before requesting staging or recording.
    // The cache mutex protects these provisional slots from fence consumers.
    pending_downloads.emplace_back();
    bool async_slot = false;
    try {
        auto& pending = pending_downloads.back();
        pending.copies.reserve(downloads.size());
        for (const auto& [copy, buffer_id] : downloads) {
            BufferCopy normalized{copy};
            normalized.src_offset = static_cast<size_t>(slot_buffers[buffer_id].CpuAddr()) +
                                    copy.src_offset;
            pending.ranges.Add(static_cast<DAddr>(normalized.src_offset), copy.size);
            pending.copies.push_back(normalized);
        }
        async_buffers.emplace_back();
        async_slot = true;
        auto& staging = async_buffers.back();
        staging.emplace(runtime.DownloadStagingBuffer(total_size_bytes, true));
        const auto& download_staging = *staging;

        runtime.PreCopyBarrier();
        // Keep the existing eight-region batches and transfer barriers.
        for (size_t first = 0; first < downloads.size();) {
            const BufferId buffer_id = downloads[first].second;
            Buffer& buffer = slot_buffers[buffer_id];
            std::array<BufferCopy, 8> copies{};
            size_t count = 0;
            do {
                auto& copy = downloads[first].first;
                copy.dst_offset += download_staging.offset;
                pending.copies[first].dst_offset = copy.dst_offset;
                buffer.MarkUsage(copy.src_offset, copy.size);
                copies[count++] = copy;
                ++first;
            } while (first < downloads.size() && count < copies.size() &&
                     downloads[first].second == buffer_id);
            runtime.CopyBuffer(download_staging.buffer, buffer,
                               std::span<const BufferCopy>{copies.data(), count}, false);
        }
        runtime.PostCopyBarrier();
    } catch (...) {
        // The staging pool retires deferred returns by the GPU tick.
        // Do not publish a partial fence or discard the dirty-range union.
        if (async_slot) {
            if (async_buffers.back()) {
                runtime.FreeDeferredStagingBuffer(*async_buffers.back());
            }
            async_buffers.pop_back();
        }
        pending_downloads.pop_back();
        throw;
    }
    committed_gpu_modified_ranges.clear();
}

template <class P>
void BufferCache<P>::CommitAsyncFlushes() {
    CommitAsyncFlushesHigh();
}

template <class P>
void BufferCache<P>::PopAsyncFlushes() {
    PopAsyncBuffers();
}

template <class P>
template <typename RangeSize>
void BufferCache<P>::ClaimCpuWrites(std::span<const std::pair<DAddr, RangeSize>> ranges) {
    for (const auto& [device_addr, size] : ranges) {
        if (IsRegionGpuModified(device_addr, size)) {
            ClearDownload(device_addr, size);
            gpu_modified_ranges.Subtract(device_addr, size);
        }
    }
}

template <class P>
Common::RangeSet<DAddr> BufferCache<P>::PendingCpuWriteRanges() {
    Common::RangeSet<DAddr> ranges;
    if (pending_cpu_writes) {
        pending_cpu_writes([&ranges](DAddr address, size_t size) {
            ranges.Add(address, size);
        });
    }
    return ranges;
}

template <class P>
void BufferCache<P>::WriteDownloadedMemory(const Common::RangeSet<DAddr>& cpu_written,
                                           DAddr device_addr, const u8* data, u64 size) {
    if (size == 0) {
        return;
    }
#ifdef PS5_NATIVE
    // Lichii: completed GPU readback may land directly when no newer CPU
    // write overlaps. Avoid a temporary RangeSet/subtractions for every
    // uncontended download while the BufferCache mutex is held.
    // Intersects fails closed on invalid or overflowing spans.
    if (!cpu_written.Intersects(device_addr, size)) {
        device_memory.WriteBlockUnsafe(device_addr, data, size);
        return;
    }
#endif
    Common::RangeSet<DAddr> writable;
    writable.Add(device_addr, size);
    cpu_written.ForEachInRange(device_addr, size, [&writable](DAddr start, DAddr end) {
        writable.Subtract(start, end - start);
    });
    writable.ForEach([&](DAddr start, DAddr end) {
        device_memory.WriteBlockUnsafe(start, data + (start - device_addr), end - start);
    });
}

template <class P>
void BufferCache<P>::PopAsyncBuffers() {
    if (async_buffers.empty()) {
        return;
    }
    if (!async_buffers.front().has_value()) {
        async_buffers.pop_front();
        return;
    }
    auto& pending = pending_downloads.front();
    auto& async_buffer = async_buffers.front();
    u8* base = async_buffer->mapped_span.data();
    const size_t base_offset = async_buffer->offset;
    // The fencing thread may land an older GPU snapshot while the guest CPU
    // has already produced newer bytes. Preserve every pending CPU range.
    const Common::RangeSet<DAddr> cpu_written = PendingCpuWriteRanges();
    for (const auto& copy : pending.copies) {
        const DAddr device_addr = static_cast<DAddr>(copy.src_offset);
        const u64 dst_offset = copy.dst_offset - base_offset;
        const u8* read_mapped_memory = base + dst_offset;
        pending.ranges.ForEachInRange(device_addr, copy.size, [&](DAddr start, DAddr end) {
            WriteDownloadedMemory(cpu_written, start,
                                  &read_mapped_memory[start - device_addr], end - start);
        });
    }
    async_buffers_death_ring.emplace_back(*async_buffer);
    try {
        // Only this fence's still-valid bytes can retire GPU ownership.
        pending.ranges.ForEach([&](DAddr start, DAddr end) {
            gpu_modified_ranges.Subtract(start, end - start);
        });
    } catch (...) {
        async_buffers_death_ring.pop_back();
        throw;
    }
    async_buffers.pop_front();
    pending_downloads.pop_front();
}

template <class P>
bool BufferCache<P>::IsRegionGpuModified(DAddr addr, size_t size) {
#ifdef PS5_NATIVE
    // Native RangeSet owner is selected together with this BufferCache.
    // Avoid walking every fragmented GPU-written interval under the cache mutex.
    return gpu_modified_ranges.Intersects(addr, size);
#else
    bool is_dirty = false;
    gpu_modified_ranges.ForEachInRange(addr, size, [&](DAddr, DAddr) { is_dirty = true; });
    return is_dirty;
#endif
}

template <class P>
bool BufferCache<P>::IsRegionRegistered(DAddr addr, size_t size) {
    // An empty CPU write does not overlap any registered cache buffer.
    if (size == 0) {
        return false;
    }
    // The page_table has exactly 16 GiB of guest-physical address space.
    // Reject unrepresentable/overflowing spans before addr + size or page_table[].
    constexpr DAddr kTableAddressLimit = DAddr{1} << 34;
    if (addr >= kTableAddressLimit || size > kTableAddressLimit - addr) {
        return false;
    }
    const DAddr end_addr = addr + size;
    const u64 page_end = Common::DivCeil(end_addr, CACHING_PAGESIZE);
    for (u64 page = addr >> CACHING_PAGEBITS; page < page_end;) {
        const BufferId buffer_id = page_table[page];
        if (!buffer_id) {
            ++page;
            continue;
        }
        Buffer& buffer = slot_buffers[buffer_id];
        const DAddr buf_start_addr = buffer.CpuAddr();
        const DAddr buf_end_addr = buf_start_addr + buffer.SizeBytes();
        if (buf_start_addr < end_addr && addr < buf_end_addr) {
            return true;
        }
        // The first page can contain a buffer ending before addr. A later
        // page may belong to another registered buffer intersecting the span.
        // Do not skip all remaining pages after one non-overlapping owner.
        ++page;
    }
    return false;
}

template <class P>
bool BufferCache<P>::IsRegionCpuModified(DAddr addr, size_t size) {
    return memory_tracker.IsRegionCpuModified(addr, size);
}

template <class P>
bool BufferCache<P>::ValidateIndexBinding() {
    const auto& draw_state = maxwell3d->draw_manager.draw_state;
    const auto& index = draw_state.index_buffer;
    if (!current_draw_indirect && index.count == 0) {
        return true;
    }
    const Binding& binding = channel_state->index_buffer;
    const u64 element_bytes = index.FormatSizeInBytes();
    u64 required_count = index.count;
    if constexpr (!HAS_FULL_INDEX_AND_PRIMITIVE_SUPPORT) {
        // Vulkan's quad conversion emits only complete primitives. A
        // trailing guest index that cannot make a quad must not reject an
        // otherwise valid index buffer before the conversion planner runs.
        // Leave direct GL semantics and indirect commands unchanged.
        if (!current_draw_indirect && index.count >= 4) {
            if (draw_state.topology == Maxwell::PrimitiveTopology::Quads) {
                required_count = (u64{index.count} / 4) * 4;
            } else if (draw_state.topology == Maxwell::PrimitiveTopology::QuadStrip) {
                required_count = ((u64{index.count} - 2) / 2) * 2 + 2;
            }
        }
    }
    const u64 required = (u64{index.first} + required_count) * element_bytes;
    if (!element_bytes || !binding.size ||
        (!current_draw_indirect && required > binding.size)) {
        return false;
    }
    if (binding.segment_count != 0) {
        if constexpr (requires { runtime.PrepareMultiRangeIndirectBuffer(u64{}); }) {
            if (binding.segment_count < 2 ||
                binding.segment_first > graphics_segments.size() ||
                binding.segment_count > graphics_segments.size() - binding.segment_first) {
                return false;
            }
            const auto segments = std::span<const MultiRangeSegment>(graphics_segments).subspan(
                binding.segment_first, binding.segment_count);
            u64 covered = 0;
            for (const MultiRangeSegment& segment : segments) {
                if (!segment.buffer_id || !slot_buffers.contains(segment.buffer_id) ||
                    segment.size == 0 || segment.size > binding.size - covered) {
                    return false;
                }
                const Buffer& owner = slot_buffers[segment.buffer_id];
                if (!owner.Handle() || owner.IsFallback() ||
                    segment.device_addr < owner.CpuAddr()) {
                    return false;
                }
                const u64 offset = owner.Offset64(segment.device_addr);
                if (offset > owner.SizeBytes() ||
                    segment.size > owner.SizeBytes() - offset) {
                    return false;
                }
                covered += segment.size;
            }
            if (covered != binding.size) {
                return false;
            }
            return runtime.CanBindIndexBuffer(draw_state.topology, index.format, 0,
                                              binding.size, index.first, index.count,
                                              binding.size);
        }
        return false;
    }
    if (binding.buffer_id == NULL_BUFFER_ID ||
        !slot_buffers.contains(binding.buffer_id)) {
        return false;
    }
    Buffer& buffer = slot_buffers[binding.buffer_id];
    if (!buffer.Handle() || !buffer.IsInBounds(binding.device_addr, binding.size)) {
        return false;
    }
    if constexpr (requires { buffer.IsFallback(); }) {
        if (buffer.IsFallback()) return false;
    }
    const u64 offset = buffer.Offset64(binding.device_addr);
    if (offset % element_bytes != 0) return false;
    if constexpr (requires {
        runtime.CanBindIndexBuffer(draw_state.topology, index.format, offset,
                                   binding.size, index.first, index.count, buffer.SizeBytes());
    }) {
        return runtime.CanBindIndexBuffer(draw_state.topology, index.format, offset,
                                          binding.size, index.first, index.count, buffer.SizeBytes());
    }
    return true;
}

template <class P>
void BufferCache<P>::BindHostIndexBuffer() {
    const Binding& binding = channel_state->index_buffer;
    if constexpr (requires { runtime.PrepareMultiRangeIndirectBuffer(u64{}); }) {
        if (binding.segment_count >= 2) {
            // Assemble the guest's logical index stream from the current GPU
            // owners; reading guest CPU RAM here would lose GPU-produced indices.
            const auto segments = std::span<const MultiRangeSegment>(graphics_segments).subspan(
                binding.segment_first, binding.segment_count);
            runtime.ResetMultiRange();
            for (const MultiRangeSegment& segment : segments) {
                Buffer& owner = slot_buffers[segment.buffer_id];
                TouchBuffer(owner, segment.buffer_id);
                SynchronizeBuffer(owner, segment.device_addr, segment.size);
                const u64 offset = owner.Offset64(segment.device_addr);
                owner.MarkUsage(offset, segment.size);
                runtime.PushMultiRangeSource(owner, offset, segment.size);
            }
            const u64 key = 0x6a09e667f3bcc909ULL ^
                            (static_cast<u64>(gpu_memory->GetID()) << 48) ^ binding.gpu_addr;
            // A GPU write need not increment the source cache's CPU upload tick.
            runtime.InvalidateMultiRange(key);
            const auto gathered = runtime.PrepareMultiRangeIndirectBuffer(key);
            if (!gathered) {
                span_admission_failed = true;
                return;
            }
            runtime.BarrierBeforeIndexRead();
            const auto& draw_state = maxwell3d->draw_manager.draw_state;
            runtime.BindIndexBuffer(draw_state.topology, draw_state.index_buffer.format,
                                    draw_state.index_buffer.first, draw_state.index_buffer.count,
                                    gathered, 0, binding.size);
            return;
        }
    }
    Buffer& buffer = slot_buffers[channel_state->index_buffer.buffer_id];
    TouchBuffer(buffer, channel_state->index_buffer.buffer_id);
    const u64 offset = channel_state->index_buffer.buffer_id != NULL_BUFFER_ID
                           ? buffer.Offset64(channel_state->index_buffer.device_addr) : 0;
    const u32 size = channel_state->index_buffer.size;
    const auto& draw_state = maxwell3d->draw_manager.draw_state;
    if (draw_state.inline_index_draw_indexes.empty()) {
        SynchronizeBuffer(buffer, channel_state->index_buffer.device_addr, size);
    } else {
        if constexpr (USE_MEMORY_MAPS_FOR_UPLOADS) {
            auto upload_staging = runtime.UploadStagingBuffer(size);
            std::array<BufferCopy, 1> copies{{BufferCopy{.src_offset = upload_staging.offset, .dst_offset = 0, .size = size}}};
            std::memcpy(upload_staging.mapped_span.data(), draw_state.inline_index_draw_indexes.data(), size);
            runtime.CopyBuffer(buffer, upload_staging.buffer, copies, true);
        } else {
            buffer.ImmediateUpload(0, draw_state.inline_index_draw_indexes);
        }
    }
    if constexpr (HAS_FULL_INDEX_AND_PRIMITIVE_SUPPORT) {
        // OpenGL direct draws consume first via the bound byte offset.
        // Indirect draws carry their own firstIndex in the command stream.
        const u64 first_bytes = current_draw_indirect ? 0 :
            u64{draw_state.index_buffer.first} * draw_state.index_buffer.FormatSizeInBytes();
        const u64 new_offset = offset + first_bytes;
        buffer.MarkUsage(offset, size);
        runtime.BindIndexBuffer(buffer, new_offset, first_bytes <= size ?
            static_cast<u32>(size - first_bytes) : 0);
    } else {
        buffer.MarkUsage(offset, size);
        runtime.BindIndexBuffer(draw_state.topology, draw_state.index_buffer.format, draw_state.index_buffer.first, draw_state.index_buffer.count, buffer, offset, size);
    }
}

template <class P>
void BufferCache<P>::BindHostVertexBuffer(u32 index, Buffer& buffer, u64 offset, u32 size,
                                          u32 stride) {
    if constexpr (IS_OPENGL) {
        runtime.BindVertexBuffer(index, buffer, offset, size, stride);
    } else {
        runtime.BindVertexBuffer(index, buffer.Handle(), offset, size, stride);
    }
}

template <class P>
Binding& BufferCache<P>::VertexBufferSlot(u32 index) {
    ASSERT(index < NUM_VERTEX_BUFFERS);
    return v_buffer[index];
}

template <class P>
const Binding& BufferCache<P>::VertexBufferSlot(u32 index) const {
    ASSERT(index < NUM_VERTEX_BUFFERS);
    return v_buffer[index];
}

template <class P>
void BufferCache<P>::UpdateVertexBufferSlot(u32 index, const Binding& binding) {
    Binding& slot = VertexBufferSlot(index);
    if (slot.device_addr != binding.device_addr || slot.size != binding.size ||
        slot.gpu_addr != binding.gpu_addr ||
        slot.segment_count != binding.segment_count) {
        ++vertex_buffers_serial;
    }
    slot = binding;
    if ((binding.buffer_id != NULL_BUFFER_ID || binding.segment_count >= 2) &&
        binding.size != 0) {
        enabled_vertex_buffers_mask |= (1u << index);
    } else {
        enabled_vertex_buffers_mask &= ~(1u << index);
    }
}

template <class P>
void BufferCache<P>::BindHostVertexBuffers() {

#ifdef __ANDROID__
    const bool use_optimized_vertex_buffers = Settings::values.use_optimized_vertex_buffers.GetValue();
#else
    constexpr bool use_optimized_vertex_buffers = true;
#endif

    if (use_optimized_vertex_buffers) {
        auto& flags = maxwell3d->dirty.flags;
        u32 enabled_mask = enabled_vertex_buffers_mask;
        HostBindings<Buffer> bindings{};
        u32 last_index = (std::numeric_limits<u32>::max)();
        const auto flush_bindings = [&]() {
            if (bindings.buffers.empty()) {
                return;
            }
            bindings.max_index = bindings.min_index + static_cast<u32>(bindings.buffers.size());
            runtime.BindVertexBuffers(bindings);
            bindings = HostBindings<Buffer>{};
            last_index = (std::numeric_limits<u32>::max)();
        };
        while (enabled_mask != 0) {
            const u32 index = std::countr_zero(enabled_mask);
            enabled_mask &= (enabled_mask - 1);
            const Binding& binding = VertexBufferSlot(index);
            if constexpr (requires { runtime.PrepareMultiRangeIndirectBuffer(u64{}); }) {
                if (binding.segment_count >= 2) {
                    flush_bindings();
                    if (binding.segment_first > graphics_segments.size() ||
                        binding.segment_count > graphics_segments.size() - binding.segment_first) {
                        span_admission_failed = true;
                        return;
                    }
                    const auto segments = std::span<const MultiRangeSegment>(graphics_segments)
                                              .subspan(binding.segment_first, binding.segment_count);
                    runtime.ResetMultiRange();
                    u64 covered = 0;
                    for (const MultiRangeSegment& segment : segments) {
                        if (segment.buffer_id == NULL_BUFFER_ID ||
                            !slot_buffers.contains(segment.buffer_id) || !segment.size ||
                            covered > binding.size ||
                            segment.size > binding.size - covered) {
                            span_admission_failed = true;
                            return;
                        }
                        Buffer& owner = slot_buffers[segment.buffer_id];
                        if (!owner.Handle() || owner.IsFallback() ||
                            segment.device_addr < owner.CpuAddr()) {
                            span_admission_failed = true;
                            return;
                        }
                        const u64 offset = owner.Offset64(segment.device_addr);
                        if (offset > owner.SizeBytes() ||
                            segment.size > owner.SizeBytes() - offset) {
                            span_admission_failed = true;
                            return;
                        }
                        TouchBuffer(owner, segment.buffer_id);
                        SynchronizeBuffer(owner, segment.device_addr, segment.size);
                        owner.MarkUsage(offset, segment.size);
                        runtime.PushMultiRangeSource(owner, offset, segment.size);
                        covered += segment.size;
                    }
                    if (covered != binding.size) {
                        span_admission_failed = true;
                        return;
                    }
                    const u64 key = 0xbb67ae8584caa73bULL ^
                                    (static_cast<u64>(gpu_memory->GetID()) << 48) ^
                                    binding.gpu_addr ^ (static_cast<u64>(index) << 56);
                    // GPU writes do not necessarily change the CPU upload tick.
                    runtime.InvalidateMultiRange(key);
                    const auto gathered = runtime.PrepareMultiRangeIndirectBuffer(key);
                    if (!gathered) {
                        span_admission_failed = true;
                        return;
                    }
                    runtime.BarrierBeforeVertexRead();
                    runtime.BindVertexBuffer(index, gathered, 0, binding.size,
                                             maxwell3d->regs.vertex_streams[index].stride);
                    flags[Dirty::VertexBuffer0 + index] = false;
                    continue;
                }
            }
            Buffer& buffer = slot_buffers[binding.buffer_id];
            TouchBuffer(buffer, binding.buffer_id);
            SynchronizeBuffer(buffer, binding.device_addr, binding.size);
            if (!flags[Dirty::VertexBuffer0 + index]) {
                flush_bindings();
                continue;
            }
            flags[Dirty::VertexBuffer0 + index] = false;
            const u32 stride = maxwell3d->regs.vertex_streams[index].stride;
            const u64 offset = binding.buffer_id != NULL_BUFFER_ID ? buffer.Offset64(binding.device_addr) : 0;
            buffer.MarkUsage(offset, binding.size);
            if (!bindings.buffers.empty() && index != last_index + 1) {
                flush_bindings();
            }
            if (bindings.buffers.empty()) {
                bindings.min_index = index;
            }
            bindings.buffers.push_back(&buffer);
            bindings.offsets.push_back(offset);
            bindings.sizes.push_back(binding.size);
            bindings.strides.push_back(stride);
            last_index = index;
        }
        flush_bindings();
    } else {
        HostBindings<typename P::Buffer> host_bindings;
        bool any_valid{false};
        auto& flags = maxwell3d->dirty.flags;
        for (u32 index = 0; index < NUM_VERTEX_BUFFERS; ++index) {
            const Binding& binding = channel_state->vertex_buffers[index];
            Buffer& buffer = slot_buffers[binding.buffer_id];
            TouchBuffer(buffer, binding.buffer_id);
            SynchronizeBuffer(buffer, binding.device_addr, binding.size);
            if (!flags[Dirty::VertexBuffer0 + index]) {
                continue;
            }
            flags[Dirty::VertexBuffer0 + index] = false;

            host_bindings.min_index = (std::min)(host_bindings.min_index, index);
            host_bindings.max_index = (std::max)(host_bindings.max_index, index);
            any_valid = true;
        }

        if (any_valid) {
            host_bindings.max_index++;
            for (u32 index = host_bindings.min_index; index < host_bindings.max_index; index++) {
                flags[Dirty::VertexBuffer0 + index] = false;

                const Binding& binding = channel_state->vertex_buffers[index];
                Buffer& buffer = slot_buffers[binding.buffer_id];

                const u32 stride = maxwell3d->regs.vertex_streams[index].stride;
                const u64 offset = binding.buffer_id != NULL_BUFFER_ID ? buffer.Offset64(binding.device_addr) : 0;
                buffer.MarkUsage(offset, binding.size);

                host_bindings.buffers.push_back(&buffer);
                host_bindings.offsets.push_back(offset);
                host_bindings.sizes.push_back(binding.size);
                host_bindings.strides.push_back(stride);
            }
            runtime.BindVertexBuffers(host_bindings);
        }
    }
}

template <class P>
void BufferCache<P>::BindHostDrawIndirectBuffers() {
    const auto bind_buffer = [this](const Binding& binding) {
        // An unmapped or rejected guest indirect draw has no real VkBuffer.
        // Never touch or synchronize the null sentinel as if it were live.
        if (binding.buffer_id == NULL_BUFFER_ID || binding.size == 0) {
            return;
        }
        const auto [buffer, offset] = LookupCPUBuffer(binding.device_addr, binding.size);
        if (!buffer || !slot_buffers.contains(binding.buffer_id) ||
            buffer != &slot_buffers[binding.buffer_id] || offset % sizeof(u32) != 0 ||
            !buffer->Handle()) {
            return;
        }
        if constexpr (requires { buffer->IsFallback(); }) {
            if (buffer->IsFallback()) return;
        }
        TouchBuffer(*buffer, binding.buffer_id);
        SynchronizeBuffer(*buffer, binding.device_addr, binding.size);
        buffer->MarkUsage(offset, binding.size);
    };
    if (current_draw_indirect->include_count) {
        bind_buffer(channel_state->count_buffer_binding);
    }
    bind_buffer(channel_state->indirect_buffer_binding);
}

template <class P>
void BufferCache<P>::BindHostGraphicsUniformBuffers(size_t stage) {
    u32 dirty = ~0U;
    if constexpr (HAS_PERSISTENT_UNIFORM_BUFFER_BINDINGS) {
        dirty = std::exchange(channel_state->dirty_uniform_buffers[stage], 0);
    }
    u32 binding_index = 0;
    ForEachEnabledBit(channel_state->enabled_uniform_buffer_masks[stage], [&](u32 index) {
        const bool needs_bind = ((dirty >> index) & 1) != 0;
        BindHostGraphicsUniformBuffer(stage, index, binding_index, needs_bind);
        if constexpr (NEEDS_BIND_UNIFORM_INDEX) {
            ++binding_index;
        }
    });
}

template <class P>
void BufferCache<P>::BindHostGraphicsUniformBuffer(size_t stage, u32 index, u32 binding_index, bool needs_bind) {
    ++channel_state->uniform_cache_shots[0];
    // NVN2 constant banks 24..31 are eight 256-byte root tables. The
    // Ampere lowerer maps them into bank 17 at offsets 0..2047. Games do not
    // bind bank 17 for this path, so stream the exact table words only when
    // the guest left that bank unbound.
    if (index == 17 && maxwell3d->root_tables.loaded &&
        channel_state->uniform_buffers[stage][index].size == 0) {
        const auto& words = maxwell3d->root_tables.tables;
        static_assert(sizeof(words) == 8 * 256);
        const u32 size = (*channel_state->uniform_buffer_sizes)[stage][index];
        const u32 copied = (std::min)(size, static_cast<u32>(sizeof(words)));
        if constexpr (IS_OPENGL) {
            std::array<u8, sizeof(words)> data{};
            std::memcpy(data.data(), words.data(), copied);
            runtime.BindFastUniformBuffer(stage, binding_index, copied);
            runtime.PushFastUniformBuffer(stage, binding_index,
                                          std::span<const u8>(data.data(), copied));
        } else {
            const std::span<u8> span =
                runtime.BindMappedUniformBuffer(stage, binding_index, size);
            std::memset(span.data(), 0, span.size());
            std::memcpy(span.data(), words.data(), copied);
        }
        channel_state->fast_bound_uniform_buffers[stage] |= 1u << binding_index;
        channel_state->uniform_buffer_binding_sizes[stage][binding_index] = size;
        return;
    }
    const Binding& binding = channel_state->uniform_buffers[stage][index];
    const DAddr device_addr = binding.device_addr;
    const u32 size = (std::min)(binding.size, (*channel_state->uniform_buffer_sizes)[stage][index]);
    Buffer& buffer = slot_buffers[binding.buffer_id];
    TouchBuffer(buffer, binding.buffer_id);
    const bool has_host_buffer = binding.buffer_id != NULL_BUFFER_ID;
    const u32 offset = has_host_buffer ? buffer.Offset(device_addr) : 0;
    const bool needs_alignment_stream = [&]() {
        if constexpr (IS_OPENGL) {
            return false;
        } else {
            if (!has_host_buffer) {
                return false;
            }
            const u32 alignment = runtime.GetUniformBufferAlignment();
            return alignment > 1 && (offset % alignment) != 0;
        }
    }();
    const bool use_fast_buffer = needs_alignment_stream
        || (has_host_buffer && size <= channel_state->uniform_buffer_skip_cache_size
            && !memory_tracker.IsRegionGpuModified(device_addr, size));
    if (use_fast_buffer) {
        if constexpr (IS_OPENGL) {
            if (runtime.HasFastBufferSubData()) {
                // Fast path for Nvidia
                const bool should_fast_bind =
                    !HasFastUniformBufferBound(stage, binding_index) ||
                    channel_state->uniform_buffer_binding_sizes[stage][binding_index] != size;
                if (should_fast_bind) {
                    // We only have to bind when the currently bound buffer is not the fast version
                    channel_state->fast_bound_uniform_buffers[stage] |= 1u << binding_index;
                    channel_state->uniform_buffer_binding_sizes[stage][binding_index] = size;
                    runtime.BindFastUniformBuffer(stage, binding_index, size);
                }
                const auto span = ImmediateBufferWithData(device_addr, size);
                runtime.PushFastUniformBuffer(stage, binding_index, span);
                return;
            }
        }
        channel_state->fast_bound_uniform_buffers[stage] |= 1u << binding_index;
        channel_state->uniform_buffer_binding_sizes[stage][binding_index] = size;
        // Stream buffer path to avoid stalling on non-Nvidia drivers or Vulkan
        const std::span<u8> span = runtime.BindMappedUniformBuffer(stage, binding_index, size);
        device_memory.ReadBlockUnsafe(device_addr, span.data(), size);
        return;
    }
    // Classic cached path
    if (SynchronizeBuffer(buffer, device_addr, size)) {
        ++channel_state->uniform_cache_hits[0];
    }
    // Skip binding if it's not needed and if the bound buffer is not the fast version
    // This exists to avoid instances where the fast buffer is bound and a GPU write happens
    needs_bind |= HasFastUniformBufferBound(stage, binding_index);
    if constexpr (HAS_PERSISTENT_UNIFORM_BUFFER_BINDINGS) {
        needs_bind |= channel_state->uniform_buffer_binding_sizes[stage][binding_index] != size;
    }
    if (!needs_bind) {
        return;
    }
    if constexpr (IS_OPENGL) {
        // Mark the index as dirty if offset doesn't match
        const bool is_copy_bind = offset != 0 && !runtime.SupportsNonZeroUniformOffset();
        channel_state->dirty_uniform_buffers[stage] |= (is_copy_bind ? 1U : 0U) << index;
    }
    if constexpr (HAS_PERSISTENT_UNIFORM_BUFFER_BINDINGS) {
        channel_state->uniform_buffer_binding_sizes[stage][binding_index] = size;
    }
    buffer.MarkUsage(offset, size);
    if constexpr (NEEDS_BIND_UNIFORM_INDEX) {
        runtime.BindUniformBuffer(stage, binding_index, buffer, offset, size);
    } else {
        runtime.BindUniformBuffer(buffer, offset, size);
    }
    channel_state->fast_bound_uniform_buffers[stage] &= ~(1u << binding_index);
}

template <class P>
void BufferCache<P>::RefreshMultiRangeSegments(std::vector<MultiRangeSegment>& pool) {
    if constexpr (requires { runtime.BindMultiRangeStorageBuffer(u64{}, bool{}); }) {
        if (pool.empty() || span_admission_failed) {
            return;
        }
        // Later FindBuffer calls may merge away an earlier segment owner.
        // DeleteBuffer scrubs the slot IDs, but a reused slot also has to
        // cover the original physical range before it can be accepted.
        const auto owner_valid = [this](const MultiRangeSegment& segment) {
            if (!segment.buffer_id || !slot_buffers.contains(segment.buffer_id) ||
                segment.size == 0) {
                return false;
            }
            const Buffer& buffer = slot_buffers[segment.buffer_id];
            if (segment.device_addr < buffer.CpuAddr()) {
                return false;
            }
            const u64 offset = buffer.Offset64(segment.device_addr);
            return offset <= buffer.SizeBytes() &&
                   segment.size <= buffer.SizeBytes() - offset;
        };
        // A later resolution may invalidate an earlier one. Bound the retry;
        // never bind stale owners or loop indefinitely on an OOM/replacement.
        for (u32 pass = 0; pass < 16; ++pass) {
            for (MultiRangeSegment& segment : pool) {
                if (!owner_valid(segment)) {
                    segment.buffer_id = FindBuffer(segment.device_addr, segment.size,
                                                   runtime.PrefersSparseSources());
                }
            }
            if (std::ranges::all_of(pool, owner_valid)) {
                return;
            }
        }
        if (!channel_state->has_deleted_buffers) {
            span_admission_failed = true;
        }
    }
}

template <class P>
void BufferCache<P>::ResolveMultiRangeStorage(Binding& binding, bool is_written,
                                              std::vector<MultiRangeSegment>& pool) {
    binding.segment_first = 0;
    binding.segment_count = 0;
    if constexpr (requires { runtime.BindMultiRangeStorageBuffer(u64{}, bool{}); }) {
        if (binding.size == 0) {
            return;
        }
        const VirtualSegments* found =
            virtual_ranges.Query(*gpu_memory, binding.gpu_addr, binding.size);
        if (!found || found->empty()) {
            span_admission_failed = true;
            return;
        }
        if (found->size() == 1) {
            // Only a proven physical interval may use the ordinary binding.
            if (found->front().device_addr != binding.device_addr ||
                found->front().size != binding.size) {
                span_admission_failed = true;
            }
            return;
        }
        if (is_written && !runtime.PrefersSparseSources()) {
            // A read-only gather has no scatter-back semantics. Do not bind
            // unrelated physical pages or publish writes for this descriptor.
            span_admission_failed = true;
            return;
        }
        const VirtualSegments segments = *found;
        const u32 first = static_cast<u32>(pool.size());
        const bool prefer_sparse = runtime.PrefersSparseSources();
        for (const VirtualSegment& segment : segments) {
            const BufferId buffer_id =
                FindBuffer(segment.device_addr, segment.size, prefer_sparse);
            if (!buffer_id) {
                pool.resize(first);
                span_admission_failed = true;
                return;
            }
            pool.push_back(MultiRangeSegment{
                .buffer_id = buffer_id,
                .device_addr = segment.device_addr,
                .size = segment.size,
            });
        }
        binding.segment_first = first;
        binding.segment_count = static_cast<u32>(segments.size());
    }
}

template <class P>
bool BufferCache<P>::BindMultiRangeStorage(const Binding& binding, bool is_written,
                                           std::span<const MultiRangeSegment> pool, bool needs_sync) {
    if constexpr (requires { runtime.BindMultiRangeStorageBuffer(u64{}, bool{}); }) {
        if (binding.segment_count < 2) {
            return false;
        }
        if (binding.segment_first > pool.size() ||
            binding.segment_count > pool.size() - binding.segment_first) {
            return false;
        }
        const auto segments = pool.subspan(binding.segment_first, binding.segment_count);
        for (const MultiRangeSegment& segment : segments) {
            if (!segment.buffer_id || !slot_buffers.contains(segment.buffer_id)) {
                return false;
            }
            const Buffer& buffer = slot_buffers[segment.buffer_id];
            // Writable sparse aliases and read-only gathers both require live
            // VkBuffer sources. A fallback or failed GPU allocation must not
            // become a sparse-memory binding or a copy source.
            if (!buffer.Handle() || buffer.IsFallback() || segment.size == 0 ||
                segment.device_addr < buffer.CpuAddr()) {
                return false;
            }
            const u64 offset = buffer.Offset64(segment.device_addr);
            if (offset > buffer.SizeBytes() || segment.size > buffer.SizeBytes() - offset) {
                return false;
            }
        }
        const u64 key = (static_cast<u64>(gpu_memory->GetID()) << 48) ^ binding.gpu_addr;
        runtime.ResetMultiRange();
        for (const MultiRangeSegment& segment : segments) {
            Buffer& buffer = slot_buffers[segment.buffer_id];
            TouchBuffer(buffer, segment.buffer_id);
            SynchronizeBuffer(buffer, segment.device_addr, segment.size);
            const u64 offset = buffer.Offset64(segment.device_addr);
            buffer.MarkUsage(offset, segment.size);
            runtime.PushMultiRangeSource(buffer, offset, segment.size);
        }
        // A scheduler tick is not a content version: multiple GPU writes can
        // share it, and graphics writes need not update it. Refresh gathered
        // copies even when no CPU upload occurred; sparse aliases remain live.
        runtime.InvalidateMultiRange(key);
        if (!runtime.BindMultiRangeStorageBuffer(key, is_written)) {
            return false;
        }
        // Only a successfully bound sparse alias can publish GPU writes.
        // Rejected gathered fallbacks must not invalidate CPU-owned data
        // or supersede pending GPU download snapshots.
        if (is_written) {
            for (const MultiRangeSegment& segment : segments) {
                MarkWrittenBuffer(segment.buffer_id, segment.device_addr, segment.size, needs_sync);
            }
        }
        return true;
    } else {
        return false;
    }
}

template <class P>
void BufferCache<P>::BindHostGraphicsStorageBuffers(size_t stage) {
    u32 binding_index = 0;
    ForEachEnabledBit(channel_state->enabled_storage_buffers[stage], [&](u32 index) {
        const Binding& binding = channel_state->storage_buffers[stage][index];
        const bool is_written = ((channel_state->written_storage_buffers[stage] >> index) & 1) != 0;
        if (span_admission_failed) {
            return;
        }
        if (binding.segment_count != 0) {
            if (!BindMultiRangeStorage(binding, is_written, graphics_segments)) {
                span_admission_failed = true;
            }
            return;
        }
        Buffer& buffer = slot_buffers[binding.buffer_id];
        TouchBuffer(buffer, binding.buffer_id);
        const u32 size = binding.size;
        SynchronizeBuffer(buffer, binding.device_addr, size);

        const u32 offset = buffer.Offset(binding.device_addr);
        buffer.MarkUsage(offset, size);

        bool real_writable_owner = binding.buffer_id != NULL_BUFFER_ID && size != 0;
        if constexpr (requires { buffer.IsFallback(); buffer.Handle(); }) {
            // A GPU allocation may be absent without being the explicit null
            // substitute. Neither can publish guest GPU-written ranges.
            real_writable_owner = real_writable_owner && !buffer.IsFallback() &&
                                  static_cast<bool>(buffer.Handle());
        }
        if (is_written && real_writable_owner) {
            MarkWrittenBuffer(binding.buffer_id, binding.device_addr, size);
        }

        if constexpr (NEEDS_BIND_STORAGE_INDEX) {
            runtime.BindStorageBuffer(stage, binding_index, buffer, offset, size, is_written);
            ++binding_index;
        } else {
            runtime.BindStorageBuffer(buffer, offset, size, is_written);
        }
    });
}

template <class P>
void BufferCache<P>::BindHostGraphicsTextureBuffers(size_t stage) {
    ForEachEnabledBit(channel_state->enabled_texture_buffers[stage], [&](u32 index) {
        const TextureBufferBinding& binding = channel_state->texture_buffers[stage][index];
        Buffer& buffer = slot_buffers[binding.buffer_id];
        const u32 size = binding.size;
        SynchronizeBuffer(buffer, binding.device_addr, size);

        const bool is_written = ((channel_state->written_texture_buffers[stage] >> index) & 1) != 0;
        // An invalid/unmapped texel resource still takes its descriptor slot,
        // but must never publish a GPU write against the null sentinel.
        bool real_writable_owner = binding.buffer_id != NULL_BUFFER_ID && size != 0;
        if constexpr (requires { buffer.IsFallback(); buffer.Handle(); }) {
            // A GPU allocation may be absent without being the explicit null
            // substitute. Neither can publish guest GPU-written ranges.
            real_writable_owner = real_writable_owner && !buffer.IsFallback() &&
                                  static_cast<bool>(buffer.Handle());
        }
        if (is_written && real_writable_owner) {
            MarkWrittenBuffer(binding.buffer_id, binding.device_addr, size);
        }

        const u32 offset = buffer.Offset(binding.device_addr);
        const PixelFormat format = binding.format;
        buffer.MarkUsage(offset, size);
        if constexpr (SEPARATE_IMAGE_BUFFERS_BINDINGS) {
            if (((channel_state->image_texture_buffers[stage] >> index) & 1) != 0) {
                runtime.BindImageBuffer(buffer, offset, size, format);
            } else {
                runtime.BindTextureBuffer(buffer, offset, size, format);
            }
        } else {
            runtime.BindTextureBuffer(buffer, offset, size, format);
        }
    });
}

template <class P>
void BufferCache<P>::BindHostTransformFeedbackBuffers() {
    if (maxwell3d->regs.transform_feedback_enabled == 0) {
        return;
    }
    // Do not publish guest GPU writes for an unsupported Vulkan feature.
    // The actual Vulkan binding owner would return without recording anything.
    // OpenGL deliberately retains its existing transform-feedback behavior.
    if constexpr (requires { runtime.SupportsTransformFeedback(); }) {
        if (!runtime.SupportsTransformFeedback()) return;
    }
    HostBindings<typename P::Buffer> host_bindings;
    for (u32 index = 0; index < NUM_TRANSFORM_FEEDBACK_BUFFERS; ++index) {
        const Binding& binding = channel_state->transform_feedback_buffers[index];
        const auto& control = maxwell3d->regs.transform_feedback.controls[index];
        const bool has_layout = control.varying_count != 0 || control.stride != 0;

        Buffer* host_buffer = &slot_buffers[NULL_BUFFER_ID];
        u64 offset = 0;
        u32 size = 0;

        if (has_layout && binding.buffer_id != NULL_BUFFER_ID && binding.size != 0) {
            Buffer& buffer = slot_buffers[binding.buffer_id];
            // No guest write may be published for a placeholder allocation.
            // Retain the null XFB slot for the native Vulkan binding instead.
            bool real_writable_owner = true;
            if constexpr (requires { buffer.IsFallback(); buffer.Handle(); }) {
                real_writable_owner = !buffer.IsFallback() && static_cast<bool>(buffer.Handle());
            }
            if (real_writable_owner) {
                TouchBuffer(buffer, binding.buffer_id);
                size = binding.size;
                SynchronizeBuffer(buffer, binding.device_addr, size);
                MarkWrittenBuffer(binding.buffer_id, binding.device_addr, size);
                offset = buffer.Offset64(binding.device_addr);
                buffer.MarkUsage(offset, size);
                host_buffer = &buffer;
            }
        }

        host_bindings.buffers.push_back(host_buffer);
        host_bindings.offsets.push_back(offset);
        host_bindings.sizes.push_back(size);
    }
    runtime.BindTransformFeedbackBuffers(host_bindings);
}

template <class P>
void BufferCache<P>::BindHostComputeUniformBuffers() {
    if constexpr (HAS_PERSISTENT_UNIFORM_BUFFER_BINDINGS) {
        // Mark all uniform buffers as dirty
        channel_state->dirty_uniform_buffers.fill(~u32{0});
        channel_state->fast_bound_uniform_buffers.fill(0);
    }
    u32 binding_index = 0;
    ForEachEnabledBit(channel_state->enabled_compute_uniform_buffer_mask, [&](u32 index) {
        const Binding& binding = channel_state->compute_uniform_buffers[index];
        Buffer& buffer = slot_buffers[binding.buffer_id];
        TouchBuffer(buffer, binding.buffer_id);
        const u32 size =
            (std::min)(binding.size, (*channel_state->compute_uniform_buffer_sizes)[index]);
        const bool has_host_buffer = binding.buffer_id != NULL_BUFFER_ID;
        const u32 offset = has_host_buffer ? buffer.Offset(binding.device_addr) : 0;
        const bool needs_alignment_stream = [&]() {
            if constexpr (IS_OPENGL) {
                return false;
            } else {
                if (!has_host_buffer) {
                    return false;
                }
                const u32 alignment = runtime.GetUniformBufferAlignment();
                return alignment > 1 && (offset % alignment) != 0;
            }
        }();
        if constexpr (!IS_OPENGL) {
            if (needs_alignment_stream) {
                const std::span<u8> span =
                    runtime.BindMappedUniformBuffer(0, binding_index, size);
                device_memory.ReadBlockUnsafe(binding.device_addr, span.data(), size);
                return;
            }
        }

        SynchronizeBuffer(buffer, binding.device_addr, size);

        buffer.MarkUsage(offset, size);
        if constexpr (NEEDS_BIND_UNIFORM_INDEX) {
            runtime.BindComputeUniformBuffer(binding_index, buffer, offset, size);
            ++binding_index;
        } else {
            runtime.BindUniformBuffer(buffer, offset, size);
        }
    });
}

template <class P>
void BufferCache<P>::BindHostComputeStorageBuffers() {
    u32 binding_index = 0;
    ForEachEnabledBit(channel_state->enabled_compute_storage_buffers, [&](u32 index) {
        const Binding& binding = channel_state->compute_storage_buffers[index];
        const bool is_written =
            ((channel_state->written_compute_storage_buffers >> index) & 1) != 0;
        if (span_admission_failed) {
            return;
        }
        if (binding.segment_count != 0) {
            if (!BindMultiRangeStorage(binding, is_written, compute_segments, true)) {
                span_admission_failed = true;
            }
            return;
        }
        Buffer& buffer = slot_buffers[binding.buffer_id];
        TouchBuffer(buffer, binding.buffer_id);
        const u32 size = binding.size;
        SynchronizeBuffer(buffer, binding.device_addr, size);

        const u32 offset = buffer.Offset(binding.device_addr);
        buffer.MarkUsage(offset, size);

        bool real_writable_owner = binding.buffer_id != NULL_BUFFER_ID && size != 0;
        if constexpr (requires { buffer.IsFallback(); buffer.Handle(); }) {
            // A GPU allocation may be absent without being the explicit null
            // substitute. Neither can publish guest GPU-written ranges.
            real_writable_owner = real_writable_owner && !buffer.IsFallback() &&
                                  static_cast<bool>(buffer.Handle());
        }
        if (is_written && real_writable_owner) {
            MarkWrittenBuffer(binding.buffer_id, binding.device_addr, size, true);
        }

        if constexpr (NEEDS_BIND_STORAGE_INDEX) {
            runtime.BindComputeStorageBuffer(binding_index, buffer, offset, size, is_written);
            ++binding_index;
        } else {
            runtime.BindStorageBuffer(buffer, offset, size, is_written);
        }
    });
}

template <class P>
void BufferCache<P>::BindHostComputeTextureBuffers() {
    ForEachEnabledBit(channel_state->enabled_compute_texture_buffers, [&](u32 index) {
        const TextureBufferBinding& binding = channel_state->compute_texture_buffers[index];
        Buffer& buffer = slot_buffers[binding.buffer_id];
        const u32 size = binding.size;
        SynchronizeBuffer(buffer, binding.device_addr, size);

        const bool is_written =
            ((channel_state->written_compute_texture_buffers >> index) & 1) != 0;
        // Keep the null descriptor position without publishing a fake write.
        bool real_writable_owner = binding.buffer_id != NULL_BUFFER_ID && size != 0;
        if constexpr (requires { buffer.IsFallback(); buffer.Handle(); }) {
            // A GPU allocation may be absent without being the explicit null
            // substitute. Neither can publish guest GPU-written ranges.
            real_writable_owner = real_writable_owner && !buffer.IsFallback() &&
                                  static_cast<bool>(buffer.Handle());
        }
        if (is_written && real_writable_owner) {
            MarkWrittenBuffer(binding.buffer_id, binding.device_addr, size);
        }

        const u32 offset = buffer.Offset(binding.device_addr);
        const PixelFormat format = binding.format;
        buffer.MarkUsage(offset, size);
        if constexpr (SEPARATE_IMAGE_BUFFERS_BINDINGS) {
            if (((channel_state->image_compute_texture_buffers >> index) & 1) != 0) {
                runtime.BindImageBuffer(buffer, offset, size, format);
            } else {
                runtime.BindTextureBuffer(buffer, offset, size, format);
            }
        } else {
            runtime.BindTextureBuffer(buffer, offset, size, format);
        }
    });
}

template <class P>
void BufferCache<P>::DoUpdateGraphicsBuffers(bool is_indexed) {
    BufferOperations([&]() {
        graphics_segments.clear();
        if (is_indexed) {
            UpdateIndexBuffer();
        }
        UpdateVertexBuffers();
        UpdateTransformFeedbackBuffers();
        for (size_t stage = 0; stage < NUM_STAGES; ++stage) {
            UpdateUniformBuffers(stage);
            UpdateStorageBuffers(stage);
            UpdateTextureBuffers(stage);
        }
        if (current_draw_indirect) {
            UpdateDrawIndirect();
        }
        RefreshMultiRangeSegments(graphics_segments);
    });
}

template <class P>
void BufferCache<P>::DoUpdateComputeBuffers() {
    BufferOperations([&]() {
        compute_segments.clear();
        UpdateComputeUniformBuffers();
        UpdateComputeStorageBuffers();
        UpdateComputeTextureBuffers();
        RefreshMultiRangeSegments(compute_segments);
    });
}

template <class P>
void BufferCache<P>::UpdateIndexBuffer() {
    // We have to check for the dirty flags and index count
    // The index count is currently changed without updating the dirty flags
    const auto& draw_state = maxwell3d->draw_manager.draw_state;
    const auto& index_buffer_ref = draw_state.index_buffer;
    auto& flags = maxwell3d->dirty.flags;
    // The per-draw segment pool is rebuilt even when the guest registers
    // are unchanged; cached segment indices from an earlier draw are invalid.
    if (!flags[Dirty::IndexBuffer] && channel_state->index_buffer.segment_count < 2) {
        return;
    }
    flags[Dirty::IndexBuffer] = false;
    if (!draw_state.inline_index_draw_indexes.empty()) [[unlikely]] {
        const u64 inline_size = draw_state.inline_index_draw_indexes.size();
        if (inline_size > u64{~u32{0}}) {
            span_admission_failed = true;
            channel_state->index_buffer = NULL_BINDING;
            return;
        }
        const u64 buffer_size = Common::AlignUp(inline_size, u64{CACHING_PAGESIZE});
        if (buffer_size > u64{~u32{0}}) {
            span_admission_failed = true;
            channel_state->index_buffer = NULL_BINDING;
            return;
        }
        const u32 inline_index_size = static_cast<u32>(inline_size);
        if (inline_buffer_id != NULL_BUFFER_ID &&
            slot_buffers[inline_buffer_id].SizeBytes() < buffer_size) [[unlikely]] {
            // Inline indices have no guest physical address. Retire the
            // previous allocation normally, including all channel references.
            DeleteBuffer(inline_buffer_id);
        }
        if (inline_buffer_id == NULL_BUFFER_ID) [[unlikely]] {
            CreateInlineBuffer(buffer_size);
        }
        if (inline_buffer_id == NULL_BUFFER_ID) {
            channel_state->index_buffer = NULL_BINDING;
            return;
        }
        channel_state->index_buffer = Binding{
            .device_addr = 0,
            .size = inline_index_size,
            .buffer_id = inline_buffer_id,
        };
        return;
    }

    const GPUVAddr gpu_addr_begin = index_buffer_ref.StartAddress();
    const std::optional<DAddr> device_addr = gpu_memory->GpuToCpuAddress(gpu_addr_begin);
    // Both the GPU range and (first + count) * format size can exceed
    // 32 bits. Compare their full widths before bounding FindBuffer(u32).
    const u64 address_size = maxwell3d->GetIndexBufferByteSize(index_buffer_ref);
    const u64 index_count =
        static_cast<u64>(index_buffer_ref.count) + index_buffer_ref.first;
    const u64 draw_size = index_count * index_buffer_ref.FormatSizeInBytes();
    // Indirect commands supply firstIndex and indexCount from GPU memory,
    // not from these Maxwell draw-state registers. Cap direct draws by the
    // register span, but expose the guest-declared index range for indirect
    // commands; otherwise GPU-produced commands can read past the bound view.
    const u64 requested_size = current_draw_indirect ? address_size :
        (std::min)(address_size, draw_size);
    // Indirect firstIndex/indexCount come from live GPU command words and can
    // address any byte of the guest-declared range. Clamping to FindBuffer's
    // u32 limit would falsely admit a truncated index allocation. Unlike a
    // direct draw, there is no register count to bound that read.
    if (current_draw_indirect && requested_size > u64{~u32{0}}) {
        channel_state->index_buffer = NULL_BINDING;
        return;
    }
    const u32 size = static_cast<u32>((std::min)(requested_size,
                                                static_cast<u64>(~u32{0})));
    // Indexed indirect commands use their full guest-declared index extent.
    // Avoid a fresh PTE walk for each unchanged GPU draw: the native mapping
    // revision invalidates MaxContinuousRange's cache on map/unmap. Direct
    // draws retain their existing narrower and cheaper admission path.
    const bool continuous = size != 0 &&
        (gpu_memory->IsGranularRange(gpu_addr_begin, size) ||
         (current_draw_indirect
              ? gpu_memory->MaxContinuousRange(gpu_addr_begin, size) >= size
              : gpu_memory->IsContinuousRange(gpu_addr_begin, size)));
    if (!device_addr || size == 0) {
        channel_state->index_buffer = NULL_BINDING;
        return;
    }
    if (!continuous) {
        if constexpr (requires { runtime.PrepareMultiRangeIndirectBuffer(u64{}); }) {
            const VirtualSegments* found = virtual_ranges.Query(*gpu_memory, gpu_addr_begin, size);
            if (!found || found->size() < 2 ||
                found->size() > (std::numeric_limits<u32>::max)()) {
                channel_state->index_buffer = NULL_BINDING;
                return;
            }
            const size_t first = graphics_segments.size();
            if (first > (std::numeric_limits<u32>::max)() - found->size()) {
                channel_state->index_buffer = NULL_BINDING;
                return;
            }
            // FindBuffer can invalidate the virtual-range cache while merging
            // allocations. Snapshot its segments before resolving any owner.
            const VirtualSegments segments = *found;
            for (const VirtualSegment& segment : segments) {
                const BufferId owner = FindBuffer(segment.device_addr, segment.size,
                                                  runtime.PrefersSparseSources());
                if (!owner) {
                    graphics_segments.resize(first);
                    channel_state->index_buffer = NULL_BINDING;
                    return;
                }
                graphics_segments.push_back(MultiRangeSegment{
                    .buffer_id = owner,
                    .device_addr = segment.device_addr,
                    .size = segment.size,
                });
            }
            channel_state->index_buffer = Binding{
                .device_addr = segments.front().device_addr,
                .gpu_addr = gpu_addr_begin,
                .size = size,
                .buffer_id = NULL_BUFFER_ID,
                .segment_first = static_cast<u32>(first),
                .segment_count = static_cast<u32>(segments.size()),
            };
            return;
        }
        // OpenGL keeps its current fail-closed policy until it has a matching
        // live GPU gather owner, rather than binding unrelated physical pages.
        channel_state->index_buffer = NULL_BINDING;
        return;
    }
    channel_state->index_buffer = Binding{
        .device_addr = *device_addr,
        .size = size,
        .buffer_id = FindBuffer(*device_addr, size, false),
    };
}

template <class P>
void BufferCache<P>::UpdateVertexBuffers() {
    auto& flags = maxwell3d->dirty.flags;
    if (!flags[Dirty::VertexBuffers] &&
        !std::ranges::any_of(channel_state->vertex_buffers, [](const Binding& b) {
            return b.segment_count >= 2;
        })) {
        return;
    }
    flags[Dirty::VertexBuffers] = false;

    for (u32 index = 0; index < NUM_VERTEX_BUFFERS; ++index) {
        UpdateVertexBuffer(index);
    }
}

template <class P>
void BufferCache<P>::UpdateVertexBuffer(u32 index) {
    // Segment indices refer to the current draw's graphics pool.
    const bool was_segmented = channel_state->vertex_buffers[index].segment_count >= 2;
    if (!maxwell3d->dirty.flags[Dirty::VertexBuffer0 + index] && !was_segmented) {
        return;
    }
    if (was_segmented) {
        maxwell3d->dirty.flags[Dirty::VertexBuffer0 + index] = true;
    }
    const auto& array = maxwell3d->regs.vertex_streams[index];
#ifdef PS5_NATIVE
    if constexpr (!IS_OPENGL) {
        if (array.enable == 0) {
            // Lichii #2215: disabled streams never reach the Vulkan bind loop.
            // Register writes rearm both dirty flags when the stream is enabled.
            maxwell3d->dirty.flags[Dirty::VertexBuffer0 + index] = false;
            channel_state->vertex_buffers[index] = NULL_BINDING;
            UpdateVertexBufferSlot(index, NULL_BINDING);
            return;
        }
    }
#endif
    const GPUVAddr gpu_addr_begin = array.Address();
    // Decode the actual class-specific byte range before reducing it to
    // the host cache's u32 binding size. NS2 does not program a Maxwell limit.
    const u64 address_size = array.enable ? maxwell3d->GetVertexStreamByteSize(index) : 0;
    if (!IsValidVertexStreamEnd(gpu_addr_begin, address_size) ||
        !gpu_memory->IsWithinGPUAddressRange(gpu_addr_begin)) {
        channel_state->vertex_buffers[index] = NULL_BINDING;
        UpdateVertexBufferSlot(index, NULL_BINDING);
        return;
    }
    const GPUVAddr gpu_addr_end = gpu_addr_begin + address_size;
    const std::optional<DAddr> device_addr = gpu_memory->GpuToCpuAddress(gpu_addr_begin);
    u32 size = static_cast<u32>((std::min)(address_size, static_cast<u64>(~u32{0})));
    if (array.enable == 0 || size == 0 || !device_addr) {
        channel_state->vertex_buffers[index] = NULL_BINDING;
        UpdateVertexBufferSlot(index, NULL_BINDING);
        return;
    }
    // Short fragmented streams must preserve every GMMU page, including
    // vertices produced on the GPU. Keep the existing large-stream fast path.
    if constexpr (requires { runtime.PrepareMultiRangeIndirectBuffer(u64{}); }) {
        if (size < 64_MiB && gpu_memory->IsWithinGPUAddressRange(gpu_addr_end) &&
            !gpu_memory->IsGranularRange(gpu_addr_begin, size) &&
            !gpu_memory->IsContinuousRange(gpu_addr_begin, size)) {
            const VirtualSegments* found = virtual_ranges.Query(*gpu_memory, gpu_addr_begin, size);
            if (!found || found->size() < 2 ||
                found->size() > (std::numeric_limits<u32>::max)()) {
                span_admission_failed = true;
                channel_state->vertex_buffers[index] = NULL_BINDING;
                UpdateVertexBufferSlot(index, NULL_BINDING);
                return;
            }
            const size_t first = graphics_segments.size();
            if (first > (std::numeric_limits<u32>::max)() - found->size()) {
                span_admission_failed = true;
                channel_state->vertex_buffers[index] = NULL_BINDING;
                UpdateVertexBufferSlot(index, NULL_BINDING);
                return;
            }
            // FindBuffer can invalidate the virtual-range cache while joining.
            const VirtualSegments segments = *found;
            for (const VirtualSegment& segment : segments) {
                const BufferId owner = FindBuffer(segment.device_addr, segment.size,
                                                  runtime.PrefersSparseSources());
                if (owner == NULL_BUFFER_ID) {
                    graphics_segments.resize(first);
                    span_admission_failed = true;
                    channel_state->vertex_buffers[index] = NULL_BINDING;
                    UpdateVertexBufferSlot(index, NULL_BINDING);
                    return;
                }
                graphics_segments.push_back(MultiRangeSegment{
                    .buffer_id = owner,
                    .device_addr = segment.device_addr,
                    .size = segment.size,
                });
            }
            const Binding binding{
                .device_addr = segments.front().device_addr,
                .gpu_addr = gpu_addr_begin,
                .size = size,
                .buffer_id = NULL_BUFFER_ID,
                .segment_first = static_cast<u32>(first),
                .segment_count = static_cast<u32>(segments.size()),
            };
            channel_state->vertex_buffers[index] = binding;
            UpdateVertexBufferSlot(index, binding);
            maxwell3d->dirty.flags[Dirty::VertexBuffer0 + index] = true;
            return;
        }
    }
    // The host vertex buffer is a single physical allocation. A short
    // guest stream can still cross remapped GMMU pages: checking only the
    // first PTE would silently fetch vertices from the wrong guest memory.
    // Preserve the existing large-buffer fast limit and use the cache-backed
    // physical-contiguity probe only when the cheap granular check fails.
    if (!gpu_memory->IsWithinGPUAddressRange(gpu_addr_end) || size >= 64_MiB ||
        (!gpu_memory->IsGranularRange(gpu_addr_begin, size) &&
         !gpu_memory->IsContinuousRange(gpu_addr_begin, size))) {
        size = static_cast<u32>(gpu_memory->MaxContinuousRange(gpu_addr_begin, size));
        if (size == 0) {
            // No mapped contiguous data: never create a zero-byte vertex
            // buffer or retain the previous draw's vertex binding.
            channel_state->vertex_buffers[index] = NULL_BINDING;
            UpdateVertexBufferSlot(index, NULL_BINDING);
            return;
        }
    }
    const BufferId buffer_id = FindBuffer(*device_addr, size, false);
    const Binding binding{
        .device_addr = *device_addr,
        .size = size,
        .buffer_id = buffer_id,
    };
    channel_state->vertex_buffers[index] = binding;
    UpdateVertexBufferSlot(index, binding);
}

template <class P>
void BufferCache<P>::UpdateDrawIndirect() {
    const auto& params = *current_draw_indirect;
    if (!IsValidIndirectDrawCommandSpan(params.buffer_size, params.max_draw_counts,
                                        params.stride, params.is_indexed,
                                        params.is_byte_count, params.include_count)) {
        channel_state->indirect_buffer_binding = NULL_BINDING;
        channel_state->count_buffer_binding = NULL_BINDING;
        return;
    }
    const auto update = [this](GPUVAddr gpu_addr, size_t size, Binding& binding) {
        // The binding and FindBuffer accept u32 bytes. An empty or wider
        // indirect command range must not wrap into a valid-looking buffer.
        if (size == 0 || size > static_cast<size_t>(~u32{0})) {
            binding = NULL_BINDING;
            return;
        }
        if (gpu_addr % sizeof(u32) != 0 ||
            size > (std::numeric_limits<GPUVAddr>::max)() - gpu_addr) {
            binding = NULL_BINDING;
            return;
        }
        if (!gpu_memory->IsGranularRange(gpu_addr, size) &&
            !gpu_memory->IsContinuousRange(gpu_addr, size)) {
            if constexpr (requires { runtime.PrepareMultiRangeIndirectBuffer(u64{}); }) {
                // GPU-produced command words may be newer than guest CPU memory.
                // Gather the exact GMMU segments using their live GPU owners.
                const VirtualSegments* found = virtual_ranges.Query(
                    *gpu_memory, gpu_addr, static_cast<u32>(size));
                if (!found || found->size() < 2 ||
                    found->size() > (std::numeric_limits<u32>::max)()) {
                    binding = NULL_BINDING;
                    return;
                }
                const size_t first = graphics_segments.size();
                if (first > (std::numeric_limits<u32>::max)() - found->size()) {
                    binding = NULL_BINDING;
                    return;
                }
                // FindBuffer may merge owners and invalidate cached virtual
                // ranges. Snapshot their mapping before the first allocation;
                // later iterations must not dereference an evicted Query entry.
                const VirtualSegments segments = *found;
                for (const VirtualSegment& segment : segments) {
                    const BufferId owner = FindBuffer(segment.device_addr, segment.size,
                                                      runtime.PrefersSparseSources());
                    if (!owner) {
                        graphics_segments.resize(first);
                        binding = NULL_BINDING;
                        return;
                    }
                    graphics_segments.push_back(MultiRangeSegment{
                        .buffer_id = owner,
                        .device_addr = segment.device_addr,
                        .size = segment.size,
                    });
                }
                binding = Binding{
                    .device_addr = segments.front().device_addr,
                    .gpu_addr = gpu_addr,
                    .size = static_cast<u32>(size),
                    .buffer_id = NULL_BUFFER_ID,
                    .segment_first = static_cast<u32>(first),
                    .segment_count = static_cast<u32>(segments.size()),
                };
                return;
            }
            binding = NULL_BINDING;
            return;
        }
        const std::optional<DAddr> device_addr = gpu_memory->GpuToCpuAddress(gpu_addr);
        if (!device_addr || *device_addr == 0 || *device_addr % sizeof(u32) != 0) {
            binding = NULL_BINDING;
            return;
        }
        binding = Binding{
            .device_addr = *device_addr,
            .size = static_cast<u32>(size),
            .buffer_id = FindBuffer(*device_addr, static_cast<u32>(size), false),
        };
    };
    if (current_draw_indirect->include_count) {
        update(current_draw_indirect->count_start_address, sizeof(u32),
               channel_state->count_buffer_binding);
    }
    // The guest may reserve a much larger buffer than the commands consume.
    // Only the final command's last byte must be mapped and cache-owned;
    // byte-count draws consume one u32, not their vertex stride in bytes.
    // IsValidIndirectDrawCommandSpan above proves the arithmetic fits.
    const size_t command_bytes = params.is_byte_count ? sizeof(u32) :
        (params.is_indexed ? 5U : 4U) * sizeof(u32);
    const size_t consumed_bytes = params.is_byte_count ? command_bytes :
        command_bytes + (params.max_draw_counts - 1) * params.stride;
    update(params.indirect_start_address, consumed_bytes,
           channel_state->indirect_buffer_binding);
}

template <class P>
void BufferCache<P>::UpdateUniformBuffers(size_t stage) {
    ForEachEnabledBit(channel_state->enabled_uniform_buffer_masks[stage], [&](u32 index) {
        Binding& binding = channel_state->uniform_buffers[stage][index];
        if (binding.buffer_id) {
            // Already updated
            return;
        }
        // Mark as dirty
        if constexpr (HAS_PERSISTENT_UNIFORM_BUFFER_BINDINGS) {
            channel_state->dirty_uniform_buffers[stage] |= 1U << index;
        }
        // Resolve buffer
        binding.buffer_id = FindBuffer(binding.device_addr, binding.size, false);
    });
}

template <class P>
void BufferCache<P>::UpdateStorageBuffers(size_t stage) {
    ForEachEnabledBit(channel_state->enabled_storage_buffers[stage], [&](u32 index) {
        // Resolve buffer
        Binding& binding = channel_state->storage_buffers[stage][index];
        binding.buffer_id = NULL_BUFFER_ID;
        const bool is_written = ((channel_state->written_storage_buffers[stage] >> index) & 1) != 0;
        ResolveMultiRangeStorage(binding, is_written, graphics_segments);
        if (binding.segment_count == 0 && !span_admission_failed) {
            binding.buffer_id = FindBuffer(binding.device_addr, binding.size, false);
        }
    });
}

template <class P>
void BufferCache<P>::UpdateTextureBuffers(size_t stage) {
    ForEachEnabledBit(channel_state->enabled_texture_buffers[stage], [&](u32 index) {
        Binding& binding = channel_state->texture_buffers[stage][index];
        binding.buffer_id = FindBuffer(binding.device_addr, binding.size, false);
    });
}

template <class P>
void BufferCache<P>::UpdateTransformFeedbackBuffers() {
    if (maxwell3d->regs.transform_feedback_enabled == 0) {
        return;
    }
    if constexpr (requires { runtime.SupportsTransformFeedback(); }) {
        if (!runtime.SupportsTransformFeedback()) {
            // No host consumer: also avoid acquiring new guest buffer owners.
            // Clear previous channel bindings so a later valid draw cannot
            // inherit a stale transform-feedback allocation.
            channel_state->transform_feedback_buffers.fill(NULL_BINDING);
            return;
        }
    }
    for (u32 index = 0; index < NUM_TRANSFORM_FEEDBACK_BUFFERS; ++index) {
        UpdateTransformFeedbackBuffer(index);
    }
}

template <class P>
void BufferCache<P>::UpdateTransformFeedbackBuffer(u32 index) {
    const auto& binding = maxwell3d->regs.transform_feedback.buffers[index];
    const GPUVAddr base_addr = binding.Address();
    const u64 start_offset = binding.start_offset;
    const u32 size = binding.size;
    if (binding.enable == 0 || !IsValidTransformFeedbackSpan(base_addr, start_offset, size)) {
        channel_state->transform_feedback_buffers[index] = NULL_BINDING;
        return;
    }
    const GPUVAddr gpu_addr = base_addr + start_offset;
    if (!gpu_memory->IsGranularRange(gpu_addr, size) &&
        !gpu_memory->IsContinuousRange(gpu_addr, size)) {
        // A single host XFB allocation cannot scatter writes across remapped
        // physical pages. Refuse it instead of corrupting the next allocation.
        channel_state->transform_feedback_buffers[index] = NULL_BINDING;
        return;
    }
    const std::optional<DAddr> device_addr = gpu_memory->GpuToCpuAddress(gpu_addr);
    if (!device_addr || *device_addr == 0) {
        channel_state->transform_feedback_buffers[index] = NULL_BINDING;
        return;
    }
    const BufferId buffer_id = FindBuffer(*device_addr, size, false);
    channel_state->transform_feedback_buffers[index] = Binding{
        .device_addr = *device_addr,
        .size = size,
        .buffer_id = buffer_id,
    };
}

template <class P>
void BufferCache<P>::UpdateComputeUniformBuffers() {
    ForEachEnabledBit(channel_state->enabled_compute_uniform_buffer_mask, [&](u32 index) {
        Binding& binding = channel_state->compute_uniform_buffers[index];
        binding = NULL_BINDING;
        const auto& launch_desc = kepler_compute->launch_description;
        if (((launch_desc.const_buffer_enable_mask >> index) & 1) != 0) {
            const auto& cbuf = launch_desc.const_buffer_config[index];
            const std::optional<DAddr> device_addr = gpu_memory->GpuToCpuAddress(cbuf.Address());
            if (device_addr) {
                binding.device_addr = *device_addr;
                binding.size = cbuf.size;
            }
        }
        binding.buffer_id = FindBuffer(binding.device_addr, binding.size, false);
    });
}

template <class P>
void BufferCache<P>::UpdateComputeStorageBuffers() {
    ForEachEnabledBit(channel_state->enabled_compute_storage_buffers, [&](u32 index) {
        // Resolve buffer
        Binding& binding = channel_state->compute_storage_buffers[index];
        binding.buffer_id = NULL_BUFFER_ID;
        const bool is_written =
            ((channel_state->written_compute_storage_buffers >> index) & 1) != 0;
        ResolveMultiRangeStorage(binding, is_written, compute_segments);
        if (binding.segment_count == 0 && !span_admission_failed) {
            binding.buffer_id = FindBuffer(binding.device_addr, binding.size, false);
        }
    });
}

template <class P>
void BufferCache<P>::UpdateComputeTextureBuffers() {
    ForEachEnabledBit(channel_state->enabled_compute_texture_buffers, [&](u32 index) {
        Binding& binding = channel_state->compute_texture_buffers[index];
        binding.buffer_id = FindBuffer(binding.device_addr, binding.size, false);
    });
}

template <class P>
void BufferCache<P>::MarkWrittenBuffer(BufferId buffer_id, DAddr device_addr, u32 size, bool needs_sync) {
    if constexpr (!IS_OPENGL) {
        if (needs_sync) {
            Buffer& buffer = slot_buffers[buffer_id];
            buffer.setWriteTick(runtime.CurrentTick());
        }
    }
    // Lichii 15126fbd: a newer GPU write supersedes every older snapshot.
    // It must remain dirty until its own fence lands.
    for (auto& pending : pending_downloads) {
        pending.ranges.Subtract(device_addr, size);
    }
    memory_tracker.MarkRegionAsGpuModified(device_addr, size);
    gpu_modified_ranges.Add(device_addr, size);
    uncommitted_gpu_modified_ranges.Add(device_addr, size);
}

template <class P>
BufferId BufferCache<P>::FindBuffer(DAddr device_addr, u32 size, bool sparse_compatible) {
    // An unmapped/invalid guest-physical address must never index outside
    // the fixed 16 GiB page table. Keep this guard before any buffer lookup.
    const u64 page = device_addr >> CACHING_PAGEBITS;
    // Empty and explicitly unbound slots retain the ordinary null binding.
    if (device_addr == 0 || size == 0) {
        return NULL_BUFFER_ID;
    }
    if (page >= page_table.size() ||
        size > (u64{page_table.size()} << CACHING_PAGEBITS) - device_addr) {
        // A nonempty physical request is not an unbound descriptor.
        span_admission_failed = true;
        return NULL_BUFFER_ID;
    }
    const BufferId buffer_id = page_table[page];
    if (buffer_id) {
        Buffer& buffer = slot_buffers[buffer_id];
        if (buffer.IsInBounds(device_addr, size)) {
            const bool should_sync = Settings::IsGPUFenceBehaviorAccurate();
            if (should_sync) {
                SynchronizeBufferWrites(buffer);
            }
            bool usable = true;
            if constexpr (requires { buffer.IsSparseCompatible(); }) {
                if (sparse_compatible && !buffer.IsSparseCompatible()) {
                    usable = false;
                }
            }
            if (usable) {
                return buffer_id;
            }
        }
    }
    return CreateBuffer(device_addr, size, sparse_compatible);
}

template <class P>
void BufferCache<P>::SynchronizeBufferWrites(Buffer& buffer) {
    if constexpr (!IS_OPENGL) {
        const u64 buffer_tick = buffer.getWriteTick();
        // New and never-GPU-written buffers have a zero fence tick.
        // Scheduler::Wait(0) cannot wait; skip its IsFree semaphore probe.
        if (buffer_tick != 0 && !runtime.IsFree(buffer_tick)) {
            runtime.Wait(buffer_tick);
        }
    }
}

template <class P>
typename BufferCache<P>::OverlapResult BufferCache<P>::ResolveOverlaps(DAddr device_addr,
                                                                       u64 wanted_size,
                                                                       bool allow_stream_leap) {
    static constexpr int STREAM_LEAP_THRESHOLD = 16;
    boost::container::small_vector<BufferId, 16> overlap_ids;
    boost::container::small_vector<BufferId, 2> cut_ids;
    DAddr begin = device_addr;
    DAddr end = device_addr + wanted_size;
#ifdef PS5_NATIVE
    const DAddr wanted_begin = begin;
    const DAddr wanted_end = end;
#endif
    int stream_score = 0;
    bool has_stream_leap = false;
    auto expand_begin = [&](DAddr add_value) {
        static constexpr DAddr min_page = CACHING_PAGESIZE + Core::DEVICE_PAGESIZE;
        // A stream near the start of physical memory may begin before
        // min_page. Subtraction in the original test then wraps around and
        // turns an ordinary backward leap into a huge invalid GPU buffer.
        // Never move begin forwards past the range we already own.
        if (begin <= min_page || add_value > begin - min_page) {
            begin = (std::min)(begin, min_page);
            device_addr = Core::DEVICE_PAGESIZE;
            return;
        }
        begin -= add_value;
        device_addr = begin - CACHING_PAGESIZE;
    };
    auto expand_end = [&](DAddr add_value) {
        static constexpr DAddr max_page = 1ULL << Tegra::MaxwellDeviceMemoryManager::AS_BITS;
        if (add_value > max_page - end) {
            end = max_page;
            return;
        }
        end += add_value;
    };
    if (begin == 0) {
        return OverlapResult{
            .ids = std::move(overlap_ids),
            .cut = std::move(cut_ids),
            .begin = begin,
            .end = end,
            .has_stream_leap = has_stream_leap,
        };
    }
    for (; device_addr >> CACHING_PAGEBITS < Common::DivCeil(end, CACHING_PAGESIZE);
         device_addr += CACHING_PAGESIZE) {
        const BufferId overlap_id = page_table[device_addr >> CACHING_PAGEBITS];
        if (!overlap_id) {
            continue;
        }
        Buffer& overlap = slot_buffers[overlap_id];
        if (overlap.IsPicked()) {
            continue;
        }
#ifdef PS5_NATIVE
        if constexpr (!IS_OPENGL) {
            // Lichii #1534: break chains of large buffers sharing one page.
            // Unlike upstream, never introduce synchronous dirty readback here.
            // Reuse the LRU tick: a newly created or touched owner is not cut
            // this frame, so binding-resolution retries still make progress.
            constexpr u64 chain_limit = 128ULL * 1024 * 1024;
            const u64 old_size = overlap.SizeBytes();
            const DAddr old_begin = overlap.CpuAddr();
            const DAddr shared_begin = (std::max)(old_begin, wanted_begin);
            const DAddr shared_end = (std::min)(old_begin + old_size, wanted_end);
            if (old_size >= chain_limit && shared_end > shared_begin &&
                shared_end - shared_begin <= CACHING_PAGESIZE &&
                lru_cache.LastTouchTick(overlap.getLRUID()) < frame_tick &&
                !IsRegionGpuModified(old_begin, old_size) &&
                !memory_tracker.IsRegionGpuModified(old_begin, old_size) &&
                !uncommitted_gpu_modified_ranges.Intersects(old_begin, old_size) &&
                std::ranges::none_of(committed_gpu_modified_ranges, [&](const auto& ranges) {
                    return ranges.Intersects(old_begin, old_size);
                })) {
                const bool pending_download =
                    std::ranges::any_of(pending_downloads, [&](const auto& pending) {
                        return pending.ranges.Intersects(old_begin, old_size);
                    });
                if (!pending_download) {
                    cut_ids.push_back(overlap_id);
                    overlap.Pick();
                    continue;
                }
            }
        }
#endif
        overlap_ids.push_back(overlap_id);
        overlap.Pick();
        const DAddr overlap_device_addr = overlap.CpuAddr();
        const bool expands_left = overlap_device_addr < begin;
        if (expands_left) {
            begin = overlap_device_addr;
        }
        const DAddr overlap_end = overlap_device_addr + overlap.SizeBytes();
        const bool expands_right = overlap_end > end;
        if (overlap_end > end) {
            end = overlap_end;
        }
        stream_score += overlap.StreamScore();
        if (allow_stream_leap && stream_score > STREAM_LEAP_THRESHOLD && !has_stream_leap) {
            // When this memory region has been joined a bunch of times, we assume it's being used
            // as a stream buffer. Increase the size to skip constantly recreating buffers.
            has_stream_leap = true;
            // Headroom belongs on the side that just grew: a forward stream appends again
            // past the end, so slack at the begin does nothing and the next append joins
            // and recreates the buffer all over (eden-emulator/Issue-Reports#763).
            if (expands_right) {
                expand_end(CACHING_PAGESIZE * 128);
            }
            if (expands_left) {
                expand_begin(CACHING_PAGESIZE * 128);
            }
        }
    }
    return OverlapResult{
        .ids = std::move(overlap_ids),
        .cut = std::move(cut_ids),
        .begin = begin,
        .end = end,
        .has_stream_leap = has_stream_leap,
    };
}

template <class P>
void BufferCache<P>::JoinOverlap(BufferId new_buffer_id, BufferId overlap_id,
                                 bool accumulate_stream_score) {
    Buffer& new_buffer = slot_buffers[new_buffer_id];
    Buffer& overlap = slot_buffers[overlap_id];
    if (accumulate_stream_score) {
        new_buffer.IncreaseStreamScore(overlap.StreamScore() + 1);
    }
    boost::container::small_vector<BufferCopy, 10> copies;
    const size_t dst_base_offset = overlap.CpuAddr() - new_buffer.CpuAddr();
    copies.push_back(BufferCopy{
        .src_offset = 0,
        .dst_offset = dst_base_offset,
        .size = overlap.SizeBytes(),
    });
    new_buffer.MarkUsage(copies[0].dst_offset, copies[0].size);
    runtime.CopyBuffer(new_buffer, overlap, FixSmallVectorADL(copies), true);
#ifdef YUZU_LEGACY
    if (immediately_free)
        runtime.Finish();
#endif
    DeleteBuffer(overlap_id, true);
}

template <class P>
BufferId BufferCache<P>::CreateBuffer(DAddr device_addr, u64 wanted_size,
                                      bool sparse_compatible) {
    // Preserve the full interval through page alignment and overlap resolution.
    // The remaining binding/offset ABI is u32: never publish a wider owner
    // until ALL of its consumers can address it without narrowing.
    constexpr u64 max_owner_size = u64{~u32{0}};
    const u64 table_limit = u64{page_table.size()} << CACHING_PAGEBITS;
    if (wanted_size == 0 || device_addr >= table_limit ||
        wanted_size > table_limit - device_addr) {
        span_admission_failed = true;
        return NULL_BUFFER_ID;
    }
    const DAddr device_addr_end = Common::AlignUp(device_addr + wanted_size, CACHING_PAGESIZE);
    device_addr = Common::AlignDown(device_addr, CACHING_PAGESIZE);
    wanted_size = device_addr_end - device_addr;
    if (wanted_size > max_owner_size) {
        span_admission_failed = true;
        return NULL_BUFFER_ID;
    }
    auto overlap = ResolveOverlaps(device_addr, wanted_size);
    // Picked is a traversal marker, not a reservation. Clear every marker
    // before retrying or returning, including owners selected for clean cut.
    const auto unpick = [&](const OverlapResult& result) {
        for (const BufferId id : result.ids) {
            slot_buffers[id].Unpick();
        }
        for (const BufferId id : result.cut) {
            slot_buffers[id].Unpick();
        }
    };
    const auto fits = [&](const OverlapResult& result) {
        return result.begin <= device_addr && result.end >= device_addr_end &&
               result.end <= table_limit && result.end > result.begin &&
               result.end - result.begin <= max_owner_size;
    };
    unpick(overlap);
    if (!fits(overlap) && overlap.has_stream_leap) {
        // Speculative stream growth must not make an otherwise representable
        // draw fail. Re-resolve the exact required interval without the leap.
        overlap = ResolveOverlaps(device_addr, wanted_size, false);
        unpick(overlap);
    }
    if (!fits(overlap)) {
        span_admission_failed = true;
        return NULL_BUFFER_ID;
    }
    // Cut only clean, previously used owners. Normal deletion marks the
    // guest range CPU-dirty for future uploads and retains in-flight storage.
    for (const BufferId cut_id : overlap.cut) {
        DeleteBuffer(cut_id);
    }
    const u64 size = overlap.end - overlap.begin;
    const BufferId new_buffer_id =
        slot_buffers.insert(runtime, overlap.begin, size, sparse_compatible);
    auto& new_buffer = slot_buffers[new_buffer_id];
    const size_t size_bytes = new_buffer.SizeBytes();
    runtime.ClearBuffer(new_buffer, 0, size_bytes, 0);
    new_buffer.MarkUsage(0, size_bytes);
    for (const BufferId overlap_id : overlap.ids) {
        JoinOverlap(new_buffer_id, overlap_id, !overlap.has_stream_leap);
    }
    Register(new_buffer_id);
    TouchBuffer(new_buffer, new_buffer_id);
    return new_buffer_id;
}

template <class P>
void BufferCache<P>::Register(BufferId buffer_id) {
    ChangeRegister<true>(buffer_id);
}

template <class P>
void BufferCache<P>::Unregister(BufferId buffer_id) {
    ChangeRegister<false>(buffer_id);
}

template <class P>
void BufferCache<P>::CreateInlineBuffer(u64 size) {
    // The slot participates in LRU, memory accounting and GPU retirement,
    // but must never become the owner of physical guest pages at address 0.
    inline_buffer_id = slot_buffers.insert(runtime, DAddr{0}, size, false);
    auto& buffer = slot_buffers[inline_buffer_id];
    runtime.ClearBuffer(buffer, 0, buffer.SizeBytes(), 0);
    buffer.MarkUsage(0, buffer.SizeBytes());
    Register(inline_buffer_id);
}

template <class P>
template <bool insert>
void BufferCache<P>::ChangeRegister(BufferId buffer_id) {
    Buffer& buffer = slot_buffers[buffer_id];
    const auto size = buffer.SizeBytes();
    if (insert) {
        if (buffer_id != inline_buffer_id) {
            ::Eden::BufferPages::Mark(buffer.CpuAddr(), size);
        }
        total_used_memory += Common::AlignUp(size, 1024);
        buffer.setLRUID(lru_cache.Insert(buffer_id, frame_tick));
    } else {
#ifdef PS5_NATIVE
        // The driver budget snapshot is not an allocation ledger. A stale or
        // smaller snapshot must not wrap unsigned usage to UINT64_MAX when
        // removing a previously registered buffer (and trigger GC storms).
        const u64 accounted_bytes = Common::AlignUp(size, 1024);
        total_used_memory = total_used_memory >= accounted_bytes
                                ? total_used_memory - accounted_bytes : 0;
#else
        total_used_memory -= Common::AlignUp(size, 1024);
#endif
        lru_cache.Free(buffer.getLRUID());
    }
    if (buffer_id == inline_buffer_id) {
        return;
    }
    const DAddr device_addr_begin = buffer.CpuAddr();
    const DAddr device_addr_end = device_addr_begin + size;
    const u64 page_begin = device_addr_begin / CACHING_PAGESIZE;
    const u64 page_end = Common::DivCeil(device_addr_end, CACHING_PAGESIZE);
    for (u64 page = page_begin; page != page_end; ++page) {
        if constexpr (insert) {
            page_table[page] = buffer_id;
        } else {
            page_table[page] = BufferId{};
        }
    }
}

template <class P>
void BufferCache<P>::TouchBuffer(Buffer& buffer, BufferId buffer_id) noexcept {
    if (buffer_id != NULL_BUFFER_ID) {
        lru_cache.Touch(buffer.getLRUID(), frame_tick);
    }
}

template <class P>
bool BufferCache<P>::SynchronizeBuffer(Buffer& buffer, DAddr device_addr, u32 size) {
#ifdef PS5_NATIVE
    // F01: the common clean-buffer draw has no ranges to upload. Avoid the
    // destructive upload-range walk and list rebuild unless CPU dirty bits
    // are present; never skip real dirty pages or GPU-overlap filtering.
    if (!memory_tracker.IsRegionCpuModified(device_addr, size)) {
        return true;
    }
#endif
    upload_copies.clear();
    u64 total_size_bytes = 0;
    u64 largest_copy = 0;
    const DAddr buffer_start = buffer.cpu_addr_cached;
    const auto add_upload = [&](DAddr start, DAddr end) {
        if (start == end) return;
        const u64 range_size = end - start;
        upload_copies.push_back(BufferCopy{
            .src_offset = total_size_bytes,
            .dst_offset = start - buffer_start,
            .size = range_size,
        });
        total_size_bytes += range_size;
        largest_copy = (std::max)(largest_copy, range_size);
    };
    memory_tracker.ForEachUploadRange(device_addr, size, [&](u64 device_addr_out, u64 range_size) {
        DAddr upload_start = device_addr_out;
        gpu_modified_ranges.ForEachInRange(device_addr_out, range_size, [&](DAddr gpu_start, DAddr gpu_end) {
            add_upload(upload_start, gpu_start);
            upload_start = gpu_end;
        });
        add_upload(upload_start, device_addr_out + range_size);
    });
    if (total_size_bytes == 0) {
        return true;
    }
    const std::span<BufferCopy> copies_span(upload_copies.data(), upload_copies.size());
    UploadMemory(buffer, total_size_bytes, largest_copy, copies_span);
    any_buffer_uploaded = true;
    return false;
}

template <class P>
void BufferCache<P>::UploadMemory(Buffer& buffer, u64 total_size_bytes, u64 largest_copy,
                                  std::span<BufferCopy> copies) {
    if constexpr (USE_MEMORY_MAPS_FOR_UPLOADS) {
        MappedUploadMemory(buffer, total_size_bytes, copies);
    } else {
        ImmediateUploadMemory(buffer, largest_copy, copies);
    }
}

template <class P>
void BufferCache<P>::ImmediateUploadMemory([[maybe_unused]] Buffer& buffer,
                                           [[maybe_unused]] u64 largest_copy,
                                           [[maybe_unused]] std::span<const BufferCopy> copies) {
    if constexpr (!USE_MEMORY_MAPS_FOR_UPLOADS) {
        std::span<u8> immediate_buffer;
        for (const BufferCopy& copy : copies) {
            std::span<const u8> upload_span;
            const DAddr device_addr = buffer.CpuAddr() + copy.dst_offset;
            if (IsRangeGranular(device_addr, copy.size)) {
                auto* const ptr = device_memory.GetPointer<u8>(device_addr);
                if (ptr != nullptr) {
                    upload_span = std::span(ptr, copy.size);
                }
            } else {
                if (immediate_buffer.empty()) {
                    immediate_buffer = ImmediateBuffer(largest_copy);
                }
                device_memory.ReadBlockUnsafe(device_addr, immediate_buffer.data(), copy.size);
                upload_span = immediate_buffer.subspan(0, copy.size);
            }
            buffer.ImmediateUpload(copy.dst_offset, upload_span);
        }
    }
}

template <class P>
void BufferCache<P>::MappedUploadMemory([[maybe_unused]] Buffer& buffer,
                                        [[maybe_unused]] u64 total_size_bytes,
                                        [[maybe_unused]] std::span<BufferCopy> copies) {
    if constexpr (USE_MEMORY_MAPS) {
        auto upload_staging = runtime.UploadStagingBuffer(total_size_bytes);
        const std::span<u8> staging_pointer = upload_staging.mapped_span;
        for (BufferCopy& copy : copies) {
            u8* const src_pointer = staging_pointer.data() + copy.src_offset;
            const DAddr device_addr = buffer.CpuAddr() + copy.dst_offset;
            device_memory.ReadBlockUnsafe(device_addr, src_pointer, copy.size);
            // Apply the staging offset
            copy.src_offset += upload_staging.offset;
        }
        const bool can_reorder = runtime.CanReorderUpload(buffer, copies);
#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
        if constexpr (!P::IS_OPENGL) {
            runtime.CopyStagingUpload(buffer, upload_staging, copies, true, can_reorder);
        } else {
            runtime.CopyBuffer(buffer, upload_staging.buffer, copies, true, can_reorder);
        }
#else
        runtime.CopyBuffer(buffer, upload_staging.buffer, copies, true, can_reorder);
#endif
    }
}

template <class P>
bool BufferCache<P>::InlineMemory(DAddr dest_address, size_t copy_size,
                                  std::span<const u8> inlined_buffer) {
    if (copy_size == 0 || copy_size > u64{~u32{0}} ||
        copy_size > inlined_buffer.size()) {
        return false;
    }
    const bool is_dirty = IsRegionRegistered(dest_address, copy_size);
    if (!is_dirty) {
        return false;
    }
    DAddr aligned_start = Common::AlignDown(dest_address, DEVICE_PAGESIZE);
    DAddr aligned_end = Common::AlignUp(dest_address + copy_size, DEVICE_PAGESIZE);
    if (!IsRegionGpuModified(aligned_start, aligned_end - aligned_start)) {
        return false;
    }

    return InlineMemoryImplementation(dest_address, static_cast<u32>(copy_size), inlined_buffer);
}

template <class P>
bool BufferCache<P>::InlineMemoryImplementation(DAddr dest_address, u32 copy_size,
                                                std::span<const u8> inlined_buffer) {
    // Resolve the real owner before retiring dirty bytes or recording a copy.
    // The caller can preserve GPU-written siblings with WriteMemory on refusal.
    if (copy_size == 0 || copy_size > inlined_buffer.size()) {
        return false;
    }
    const BufferId buffer_id = FindBuffer(dest_address, copy_size, false);
    if (buffer_id == NULL_BUFFER_ID) {
        return false;
    }
    auto& buffer = slot_buffers[buffer_id];
    if (!buffer.IsInBounds(dest_address, copy_size)) {
        return false;
    }
    ClearDownload(dest_address, copy_size);
    gpu_modified_ranges.Subtract(dest_address, copy_size);
    SynchronizeBuffer(buffer, dest_address, copy_size);

    if constexpr (USE_MEMORY_MAPS_FOR_UPLOADS) {
        auto upload_staging = runtime.UploadStagingBuffer(copy_size);
        std::array copies{BufferCopy{
            .src_offset = upload_staging.offset,
            .dst_offset = buffer.Offset(dest_address),
            .size = copy_size,
        }};
        u8* const src_pointer = upload_staging.mapped_span.data();
        std::memcpy(src_pointer, inlined_buffer.data(), copy_size);
        const bool can_reorder = runtime.CanReorderUpload(buffer, copies);
#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
        if constexpr (!P::IS_OPENGL) {
            runtime.CopyStagingUpload(buffer, upload_staging, copies, true, can_reorder);
        } else {
            runtime.CopyBuffer(buffer, upload_staging.buffer, copies, true, can_reorder);
        }
#else
        runtime.CopyBuffer(buffer, upload_staging.buffer, copies, true, can_reorder);
#endif
    } else {
        buffer.ImmediateUpload(buffer.Offset(dest_address), inlined_buffer.first(copy_size));
    }
    return true;
}

template <class P>
void BufferCache<P>::DownloadBufferMemory(Buffer& buffer) {
    DownloadBufferMemory(buffer, buffer.CpuAddr(), buffer.SizeBytes());
}

template <class P>
void BufferCache<P>::DownloadBufferMemory(Buffer& buffer, DAddr device_addr, u64 size) {
    boost::container::small_vector<BufferCopy, 1> copies;
    u64 total_size_bytes = 0;
    u64 largest_copy = 0;
    memory_tracker.ForEachDownloadRange(
        device_addr, size, false, [&](u64 device_addr_out, u64 range_size) {
            const DAddr buffer_addr = buffer.CpuAddr();
            const auto add_download = [&](DAddr start, DAddr end) {
                const u64 new_offset = start - buffer_addr;
                const u64 new_size = end - start;
                copies.push_back(BufferCopy{
                    .src_offset = new_offset,
                    .dst_offset = total_size_bytes,
                    .size = new_size,
                });
                // Align up to avoid cache conflicts
                constexpr u64 align = 64ULL;
                constexpr u64 mask = ~(align - 1ULL);
                total_size_bytes += (new_size + align - 1) & mask;
                largest_copy = (std::max)(largest_copy, new_size);
            };

            gpu_modified_ranges.ForEachInRange(device_addr_out, range_size, add_download);
        });
    // Planning is non-destructive: retain the exact ranges and pending
    // downloads until GPU retirement and guest-memory publication succeed.
    const auto publish_download = [&] {
        memory_tracker.ForEachDownloadRangeAndClear(
            device_addr, size, [&](u64 start, u64 bytes) {
                ClearDownload(start, bytes);
                gpu_modified_ranges.Subtract(start, bytes);
            });
    };
    if (total_size_bytes == 0) {
        publish_download();
        return;
    }

    if constexpr (USE_MEMORY_MAPS) {
        auto download_staging = runtime.DownloadStagingBuffer(total_size_bytes);
        const u8* const mapped_memory = download_staging.mapped_span.data();
        const std::span<BufferCopy> copies_span(copies.data(), copies.data() + copies.size());
        for (BufferCopy& copy : copies) {
            // Modify copies to have the staging offset in mind
            copy.dst_offset += download_staging.offset;
            buffer.MarkUsage(copy.src_offset, copy.size);
        }
        runtime.CopyBuffer(download_staging.buffer, buffer, copies_span, true);
        runtime.Finish();
        // CPU writes queued during GPU retirement must win at landing.
        const Common::RangeSet<DAddr> cpu_written = PendingCpuWriteRanges();
        for (const BufferCopy& copy : copies) {
            const DAddr copy_device_addr = buffer.CpuAddr() + copy.src_offset;
            // Undo the modified offset
            const u64 dst_offset = copy.dst_offset - download_staging.offset;
            const u8* copy_mapped_memory = mapped_memory + dst_offset;
            WriteDownloadedMemory(cpu_written, copy_device_addr, copy_mapped_memory, copy.size);
        }
    } else {
        const std::span<u8> immediate_buffer = ImmediateBuffer(largest_copy);
        for (const BufferCopy& copy : copies) {
            buffer.ImmediateDownload(copy.src_offset, immediate_buffer.subspan(0, copy.size));
            const Common::RangeSet<DAddr> cpu_written = PendingCpuWriteRanges();
            const DAddr copy_device_addr = buffer.CpuAddr() + copy.src_offset;
            WriteDownloadedMemory(cpu_written, copy_device_addr, immediate_buffer.data(), copy.size);
        }
    }
    publish_download();
}

template <class P>
void BufferCache<P>::DeleteBuffer(BufferId buffer_id, bool do_not_mark) {
    if constexpr (requires { runtime.OnBufferDeleted(slot_buffers[buffer_id]); }) {
        runtime.OnBufferDeleted(slot_buffers[buffer_id]);
    }
    const auto scalar_replace = [buffer_id](Binding& binding) {
        if (binding.buffer_id == buffer_id) {
            binding.buffer_id = BufferId{};
        }
    };
    const auto replace = [scalar_replace](auto& bindings) {
        std::ranges::for_each(bindings, scalar_replace);
    };

    // Bindings are channel-owned. A deleted slot left in an inactive channel
    // can be reused by a new buffer while the old address/offset survives,
    // causing stale uniforms, texture buffers or indirect data after a switch.
    const auto scrub_channel = [&](BufferCacheChannelInfo& channel) {
        auto& flags = channel.maxwell3d.dirty.flags;
        if (channel.index_buffer.buffer_id == buffer_id) {
            channel.index_buffer.buffer_id = BufferId{};
            flags[Dirty::IndexBuffer] = true;
        }
        for (u32 index = 0; index < channel.vertex_buffers.size(); ++index) {
            auto& binding = channel.vertex_buffers[index];
            if (binding.buffer_id != buffer_id) {
                continue;
            }
            binding.buffer_id = BufferId{};
            if (&channel == channel_state) {
                UpdateVertexBufferSlot(index, binding);
            }
            flags[Dirty::VertexBuffers] = true;
            flags[Dirty::VertexBuffer0 + index] = true;
        }
        std::ranges::for_each(channel.uniform_buffers, replace);
        std::ranges::for_each(channel.storage_buffers, replace);
        std::ranges::for_each(channel.texture_buffers, replace);
        replace(channel.transform_feedback_buffers);
        scalar_replace(channel.count_buffer_binding);
        scalar_replace(channel.indirect_buffer_binding);
        replace(channel.compute_uniform_buffers);
        replace(channel.compute_storage_buffers);
        replace(channel.compute_texture_buffers);
        if constexpr (HAS_PERSISTENT_UNIFORM_BUFFER_BINDINGS) {
            channel.dirty_uniform_buffers.fill(~u32{0});
            channel.uniform_buffer_binding_sizes.fill({});
        }
        channel.has_deleted_buffers = true;
    };

    // Segment pools also retain slot IDs across allocations during a single
    // update. Scrub them before an erased slot can be reused by another owner.
    for (auto* pool : {&graphics_segments, &compute_segments}) {
        for (auto& segment : *pool) {
            if (segment.buffer_id == buffer_id) {
                segment.buffer_id = BufferId{};
            }
        }
    }
    scrub_channel(*channel_state);
    for (const size_t channel_id : active_channel_ids) {
        auto& channel = channel_storage[channel_id];
        if (&channel != channel_state) {
            scrub_channel(channel);
        }
    }

    // Mark the whole buffer as CPU written to stop tracking CPU writes
    if (!do_not_mark && buffer_id != inline_buffer_id) {
        Buffer& buffer = slot_buffers[buffer_id];
        memory_tracker.MarkRegionAsCpuModified(buffer.CpuAddr(), buffer.SizeBytes());
    }

    Unregister(buffer_id);

#ifdef YUZU_LEGACY
    if (!do_not_mark || !immediately_free) {
#endif
#if defined(PS5_NATIVE) && defined(EDEN_NS2_STAGE_BACKING)
        // R2 only: do not reclaim a deleted Vulkan owner by frame age.
        // The runtime owns the moved Buffer until real GPU completion.
        if constexpr (!P::IS_OPENGL) {
            runtime.RetainDeletedBuffer(slot_buffers[buffer_id]);
        } else {
            delayed_destruction_ring.Push(std::move(slot_buffers[buffer_id]));
        }
#else
        delayed_destruction_ring.Push(std::move(slot_buffers[buffer_id]));
#endif
#ifdef YUZU_LEGACY
    }
#endif

    slot_buffers.erase(buffer_id);
    if (buffer_id == inline_buffer_id) {
        inline_buffer_id = NULL_BUFFER_ID;
    }
}

template <class P>
Binding BufferCache<P>::StorageBufferBinding(GPUVAddr ssbo_addr, u32 cbuf_index,
                                             bool is_written, bool has_size_word,
                                             bool nvn_sized,
                                             std::optional<u64> resolved_addr,
                                             std::optional<u64> resolved_size) const {
    const GPUVAddr gpu_addr = resolved_addr ? *resolved_addr
                                            : gpu_memory->Read<u64>(ssbo_addr);

    // The address originates from guest CBUF bytes. A nonzero pointer can
    // still be outside this Maxwell/Ampere address space; do not query the
    // kind/layout map until the GPU virtual address is admitted.
    if (gpu_addr == 0 || !gpu_memory->IsWithinGPUAddressRange(gpu_addr)) {
        return NULL_BINDING;
    }

    const auto size = [&]() {
        // Preserve the full mapping extent before narrowing the binding size.
        const u32 memory_layout_size = static_cast<u32>((std::min)(
            u64{gpu_memory->GetMemoryLayoutSize(gpu_addr)}, u64{~u32{0}}));
        // Native bare-pointer records may end after the first u64. Never
        // interpret the next CBUF's word as this descriptor's size.
        const u64 next_qword = has_size_word
            ? (resolved_addr ? resolved_size.value_or(0)
                             : gpu_memory->Read<u64>(ssbo_addr + 8))
            : 0;
        const u32 packed_size = static_cast<u32>(next_qword);
        const bool next_qword_is_size = static_cast<u32>(next_qword >> 32) == 0 &&
                                        packed_size != 0 &&
                                        packed_size <= memory_layout_size;
        const u32 bare_size = (std::min)(memory_layout_size, static_cast<u32>(8_MiB));
        if (nvn_sized) {
            // NVN native records may have a neighboring word that resembles
            // a small size. Never shrink a bare pointer below its safe
            // mapping extent; only the declared larger extent is meaningful.
            return next_qword_is_size && packed_size > bare_size ? packed_size : bare_size;
        }
        if (next_qword_is_size) {
            return packed_size;
        }
        return bare_size;
    }();

    // Both read-only and writable storage buffers describe an exact guest
    // VA byte interval. The read-only page-rounding guard below is not
    // enough: writable bindings also need a non-wrapping end address before
    // GMMU translation, range-cache queries or sparse buffer publication.
    if (size == 0 || size > (std::numeric_limits<GPUVAddr>::max)() - gpu_addr) {
        return NULL_BINDING;
    }

    // Alignment only applies to the offset of the buffer
    const u32 alignment = runtime.GetStorageBufferAlignment();
    const GPUVAddr aligned_gpu_addr = Common::AlignDown(gpu_addr, alignment);
    const u64 aligned_size = gpu_addr - aligned_gpu_addr + size;
    if (aligned_size > u64{~u32{0}}) {
        return NULL_BINDING;
    }

    const std::optional<DAddr> aligned_device_addr = gpu_memory->GpuToCpuAddress(aligned_gpu_addr);
    if (!aligned_device_addr || size == 0) {
        LOG_DEBUG(HW_GPU, "Failed to find storage buffer for cbuf index {}", cbuf_index);
        return NULL_BINDING;
    }
    const std::optional<DAddr> device_addr = gpu_memory->GpuToCpuAddress(gpu_addr);
    if (!device_addr) {
        LOG_DEBUG(HW_GPU, "Unaligned storage buffer address not found for cbuf index {}",
                  cbuf_index);
        return NULL_BINDING;
    }
    // A Vulkan descriptor starts at aligned_device_addr, with the original
    // SSBO pointer represented as a byte offset. Both GMMU translations
    // must describe those SAME physical bytes. A remap (or physical address
    // overflow) inside the alignment prefix cannot be used as one buffer:
    // it would read/write another guest allocation.
    const u64 prefix_bytes = gpu_addr - aligned_gpu_addr;
    if (*aligned_device_addr > (std::numeric_limits<DAddr>::max)() - prefix_bytes ||
        *device_addr != *aligned_device_addr + prefix_bytes) {
        return NULL_BINDING;
    }
    u64 binding_size = aligned_size;
    if (!is_written) {
        // The size belongs to the guest VA interval, not to the distance
        // between two potentially unrelated physical pages.
        if (gpu_addr > (std::numeric_limits<GPUVAddr>::max)() - size -
                           (Core::DEVICE_PAGESIZE - 1)) {
            return NULL_BINDING;
        }
        const GPUVAddr gpu_end = Common::AlignUp(gpu_addr + size, Core::DEVICE_PAGESIZE);
        if (gpu_end <= aligned_gpu_addr) {
            return NULL_BINDING;
        }
        binding_size = gpu_end - aligned_gpu_addr;
    }
    if (binding_size > u64{~u32{0}}) {
        return NULL_BINDING;
    }
    const Binding binding{
        .device_addr = *aligned_device_addr,
        .gpu_addr = aligned_gpu_addr,
        .size = static_cast<u32>(binding_size),
        .buffer_id = BufferId{},
    };
    return binding;
}

template <class P>
TextureBufferBinding BufferCache<P>::GetTextureBufferBinding(GPUVAddr gpu_addr, u32 size,
                                                             PixelFormat format) {
    // A buffer texture/image is bound as one host physical allocation. A
    // valid first PTE does not prove that the remaining guest pages belong
    // to the same owner. Do not silently alias another guest resource.
    const bool continuous = size != 0 &&
        (gpu_memory->IsGranularRange(gpu_addr, size) ||
         gpu_memory->IsContinuousRange(gpu_addr, size));
    const std::optional<DAddr> device_addr = continuous
        ? gpu_memory->GpuToCpuAddress(gpu_addr) : std::nullopt;
    TextureBufferBinding binding;
    if (!device_addr || *device_addr == 0 || size == 0) {
        binding.device_addr = 0;
        binding.size = 0;
        binding.buffer_id = NULL_BUFFER_ID;
        binding.format = PixelFormat::Invalid;
    } else {
        binding.device_addr = *device_addr;
        binding.size = size;
        binding.buffer_id = BufferId{};
        binding.format = format;
    }
    return binding;
}

template <class P>
std::span<const u8> BufferCache<P>::ImmediateBufferWithData(DAddr device_addr, size_t size) {
    u8* const base_pointer = device_memory.GetPointer<u8>(device_addr);
    if (IsRangeGranular(device_addr, size) ||
        base_pointer + size == device_memory.GetPointer<u8>(device_addr + size)) {
        return std::span(base_pointer, size);
    } else {
        const std::span<u8> span = ImmediateBuffer(size);
        device_memory.ReadBlockUnsafe(device_addr, span.data(), size);
        return span;
    }
}

template <class P>
std::span<u8> BufferCache<P>::ImmediateBuffer(size_t wanted_capacity) {
    immediate_buffer_alloc.resize_destructive(wanted_capacity);
    return std::span<u8>(immediate_buffer_alloc.data(), wanted_capacity);
}

template <class P>
bool BufferCache<P>::HasFastUniformBufferBound(size_t stage, u32 binding_index) const noexcept {
    return ((channel_state->fast_bound_uniform_buffers[stage] >> binding_index) & 1u) != 0;
}

template <class P>
auto BufferCache<P>::GetDrawIndirectGpuBuffer()
    -> std::pair<decltype(std::declval<Buffer&>().Handle()), u64> {
    using Handle = decltype(std::declval<Buffer&>().Handle());
    if (prepared_indirect_gpu_valid) {
        return prepared_indirect_gpu;
    }
    const auto [direct, offset] = GetDrawIndirectBuffer();
    if (direct) {
        return {direct->Handle(), offset};
    }
    if constexpr (requires { runtime.PrepareMultiRangeIndirectBuffer(u64{}); }) {
        const Binding& binding = channel_state->indirect_buffer_binding;
        if (span_admission_failed || binding.segment_count < 2 ||
            binding.segment_first > graphics_segments.size() ||
            binding.segment_count > graphics_segments.size() - binding.segment_first) {
            return {Handle{}, 0};
        }
        const auto segments = std::span<const MultiRangeSegment>(graphics_segments).subspan(
            binding.segment_first, binding.segment_count);
        for (const MultiRangeSegment& segment : segments) {
            if (!segment.buffer_id || !slot_buffers.contains(segment.buffer_id) ||
                segment.size == 0) {
                return {Handle{}, 0};
            }
            const Buffer& owner = slot_buffers[segment.buffer_id];
            if (!owner.Handle() || owner.IsFallback() || segment.device_addr < owner.CpuAddr()) {
                return {Handle{}, 0};
            }
            const u64 rel = owner.Offset64(segment.device_addr);
            if (rel > owner.SizeBytes() || segment.size > owner.SizeBytes() - rel) {
                return {Handle{}, 0};
            }
        }
        runtime.ResetMultiRange();
        for (const MultiRangeSegment& segment : segments) {
            Buffer& owner = slot_buffers[segment.buffer_id];
            TouchBuffer(owner, segment.buffer_id);
            SynchronizeBuffer(owner, segment.device_addr, segment.size);
            const u64 rel = owner.Offset64(segment.device_addr);
            owner.MarkUsage(rel, segment.size);
            runtime.PushMultiRangeSource(owner, rel, segment.size);
        }
        const u64 key = 0x9e3779b97f4a7c15ULL ^
                        (static_cast<u64>(gpu_memory->GetID()) << 48) ^ binding.gpu_addr;
        runtime.InvalidateMultiRange(key);
        const Handle handle = runtime.PrepareMultiRangeIndirectBuffer(key);
        if (handle) {
            prepared_indirect_gpu = {handle, 0};
            prepared_indirect_gpu_valid = true;
        }
        return {handle, 0};
    }
    return {Handle{}, 0};
}

template <class P>
std::pair<typename BufferCache<P>::Buffer*, u64> BufferCache<P>::GetDrawIndirectCount() {
    const Binding& binding = channel_state->count_buffer_binding;
    if (binding.buffer_id == NULL_BUFFER_ID || binding.size == 0) {
        return {nullptr, 0};
    }
    const auto [buffer, offset] = LookupCPUBuffer(binding.device_addr, binding.size);
    // A non-null C++ cache owner is not necessarily a live GPU allocation:
    // fallback and failed allocations cannot be passed to indirect Vulkan/GL.
    if (!buffer || !slot_buffers.contains(binding.buffer_id) ||
        buffer != &slot_buffers[binding.buffer_id] || offset % sizeof(u32) != 0 ||
        !buffer->Handle()) {
        return {nullptr, 0};
    }
    if constexpr (requires { buffer->IsFallback(); }) {
        if (buffer->IsFallback()) return {nullptr, 0};
    }
    return {buffer, offset};
}

template <class P>
std::pair<typename BufferCache<P>::Buffer*, u64> BufferCache<P>::GetDrawIndirectBuffer() {
    const Binding& binding = channel_state->indirect_buffer_binding;
    if (binding.buffer_id == NULL_BUFFER_ID || binding.size == 0) {
        return {nullptr, 0};
    }
    const auto [buffer, offset] = LookupCPUBuffer(binding.device_addr, binding.size);
    // A non-null C++ cache owner is not necessarily a live GPU allocation:
    // fallback and failed allocations cannot be passed to indirect Vulkan/GL.
    if (!buffer || !slot_buffers.contains(binding.buffer_id) ||
        buffer != &slot_buffers[binding.buffer_id] || offset % sizeof(u32) != 0 ||
        !buffer->Handle()) {
        return {nullptr, 0};
    }
    if constexpr (requires { buffer->IsFallback(); }) {
        if (buffer->IsFallback()) return {nullptr, 0};
    }
    return {buffer, offset};
}

} // namespace VideoCommon
