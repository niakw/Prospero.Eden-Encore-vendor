#include "performance.h"
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <cstdio>
#include <limits>
#include "dev_vulkan.h"
#include "diagnostics.h"
#include <mutex>
#include <utility>

#include "video_core/renderer_vulkan/vk_multi_range_buffer.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/vulkan_common/vulkan_device.h"

namespace Vulkan {

MultiRangeBufferCache::MultiRangeBufferCache(const Device& device) {
    sparse_usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (device.IsBufferDeviceAddressSupported()) {
        sparse_usage |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    }
    if (!device.IsSparseBindingSupported()) {
        return;
    }
    u32 memory_type_bits = 0;
    const VkDeviceSize queried = QueryBlockSize(device, memory_type_bits);
    if (queried == 0 || memory_type_bits == 0) {
        return;
    }
    block_size = queried;
    sparse_memory_type_bits = memory_type_bits;
    use_sparse = true;
}

VkDeviceSize MultiRangeBufferCache::QueryBlockSize(const Device& device,
                                                   u32& memory_type_bits) const {
    const VkDevice logical = *device.GetLogical();
    const auto& dld = device.GetDispatchLoader();
    const VkBufferCreateInfo probe_ci{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_ALIASED_BIT,
        .size = DEFAULT_BLOCK_SIZE,
        .usage = sparse_usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };
    VkBuffer probe{};
    if (dld.vkCreateBuffer(logical, &probe_ci, nullptr, &probe) != VK_SUCCESS) {
        return 0;
    }
    const SparseBuffer owned{probe, logical, dld};
    const VkBufferMemoryRequirementsInfo2 reqs_info{
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2,
        .pNext = nullptr,
        .buffer = probe,
    };
    VkMemoryRequirements2 reqs2{
        .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2,
        .pNext = nullptr,
        .memoryRequirements = {},
    };
    dld.vkGetBufferMemoryRequirements2(logical, &reqs_info, &reqs2);
    memory_type_bits = reqs2.memoryRequirements.memoryTypeBits;
    return reqs2.memoryRequirements.alignment;
}

u64 MultiRangeBufferCache::HashSources(std::span<const MultiRangeSource> sources) const {
    u64 hash = 0xcbf29ce484222325ULL;
    const auto mix = [&hash](u64 value) {
        hash ^= value;
        hash *= 0x100000001b3ULL;
    };
    for (const MultiRangeSource& source : sources) {
        mix(u64(source.handle));
        mix(u64(source.memory));
        mix(u64(source.memory_offset));
        mix(u64(source.memory_type));
        mix(u64(source.offset));
        mix(u64(source.size));
    }
    return hash;
}

u64 MultiRangeBufferCache::HashContent(std::span<const MultiRangeSource> sources) const {
    u64 hash = 0xcbf29ce484222325ULL;
    for (const MultiRangeSource& source : sources) {
        hash ^= source.write_tick;
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

bool MultiRangeBufferCache::CanBindSparse(std::span<const MultiRangeSource> sources) const {
    if (!use_sparse || block_size == 0 || sources.empty()) {
        return false;
    }
    return std::none_of(sources.begin(), sources.end(),
                        [block = block_size, bits = sparse_memory_type_bits](auto const& e) {
                            if (e.memory == VK_NULL_HANDLE || e.memory_type >= 32 ||
                                ((bits >> e.memory_type) & 1) == 0 || e.size == 0 ||
                                e.memory_offset > std::numeric_limits<VkDeviceSize>::max() - e.offset) {
                                return true;
                            }
                            const VkDeviceSize memory_offset = e.memory_offset + e.offset;
                            return memory_offset > std::numeric_limits<VkDeviceSize>::max() - e.size ||
                                   (memory_offset % block) != 0 || (e.size % block) != 0;
                        });
}
SparseBuffer MultiRangeBufferCache::CreateSparse(const Device& device, Scheduler& scheduler,
                                                 std::span<const MultiRangeSource> sources,
                                                 VkDeviceSize total) {
    // Bound source offsets and destination extents before Vulkan allocation.
    if (sources.empty() || total == 0 ||
        sources.size() > std::numeric_limits<u32>::max()) {
        return SparseBuffer{};
    }
    VkDeviceSize checked_total = 0;
    for (const MultiRangeSource& source : sources) {
        if (source.size == 0 || source.size > total - checked_total ||
            source.memory_offset > std::numeric_limits<VkDeviceSize>::max() - source.offset ||
            source.memory_offset + source.offset >
                std::numeric_limits<VkDeviceSize>::max() - source.size) {
            return SparseBuffer{};
        }
        checked_total += source.size;
    }
    const VkDevice logical = *device.GetLogical();
    const auto& dld = device.GetDispatchLoader();
    const VkBufferCreateInfo buffer_ci{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = nullptr,
        .flags = VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_ALIASED_BIT,
        .size = total,
        .usage = sparse_usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .queueFamilyIndexCount = 0,
        .pQueueFamilyIndices = nullptr,
    };
    VkBuffer raw{};
    if (dld.vkCreateBuffer(logical, &buffer_ci, nullptr, &raw) != VK_SUCCESS) {
        return SparseBuffer{};
    }
    SparseBuffer handle{raw, logical, dld};
    std::vector<VkSparseMemoryBind> binds;
    binds.reserve(sources.size());
    VkDeviceSize resource_offset = 0;
    for (const MultiRangeSource& source : sources) {
        const VkDeviceSize physical_offset = source.memory_offset + source.offset;
#ifdef PS5_NATIVE
        // Adjacent virtual pages backed by adjacent bytes of the SAME Vulkan
        // allocation need only one sparse bind descriptor. Both sides were
        // validated for overflow and alignment before creating this buffer.
        // Keep different allocations and physical gaps as separate bindings.
        if (!binds.empty() && binds.back().memory == source.memory &&
            binds.back().resourceOffset + binds.back().size == resource_offset &&
            binds.back().memoryOffset + binds.back().size == physical_offset) {
            binds.back().size += source.size;
        } else
#endif
        {
            binds.push_back(VkSparseMemoryBind{
                .resourceOffset = resource_offset,
                .size = source.size,
                .memory = source.memory,
                .memoryOffset = physical_offset,
                .flags = 0,
            });
        }
        resource_offset += source.size;
    }
    const VkSparseBufferMemoryBindInfo buffer_bind{
        .buffer = raw,
        .bindCount = static_cast<u32>(binds.size()),
        .pBinds = binds.data(),
    };
    const VkBindSparseInfo bind_info{
        .sType = VK_STRUCTURE_TYPE_BIND_SPARSE_INFO,
        .pNext = nullptr,
        .waitSemaphoreCount = 0,
        .pWaitSemaphores = nullptr,
        .bufferBindCount = 1,
        .pBufferBinds = &buffer_bind,
        .imageOpaqueBindCount = 0,
        .pImageOpaqueBinds = nullptr,
        .imageBindCount = 0,
        .pImageBinds = nullptr,
        .signalSemaphoreCount = 0,
        .pSignalSemaphores = nullptr,
    };
    const VkFenceCreateInfo fence_ci{
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = nullptr,
        .flags = 0,
    };
    vk::Fence fence = device.GetLogical().CreateFence(fence_ci);
    VkResult bind_result = VK_ERROR_UNKNOWN;
    {
        std::scoped_lock lock{scheduler.submit_mutex};
        bind_result = device.GetGraphicsQueue().BindSparse(bind_info, *fence);
    }
    if (bind_result != VK_SUCCESS) {
        if (::Eden::DevVulkan::trace_pipelines) ::Eden::Report("multirange", "sparse bind failed");
        return SparseBuffer{};
    }
    fence.Wait();
    return handle;
}

void MultiRangeBufferCache::RetireEntry(Scheduler& scheduler, Entry& entry) {
    if (!entry.sparse_handle && !entry.gathered) {
        return;
    }
#ifdef PS5_NATIVE
    // The inline capacity is a soft watermark, not a reason to submit a
    // command buffer in the middle of binding a draw. Reclaim completed
    // handles first; only already-submitted ticks may be waited for here.
    if (retired.size() >= MAX_RETIRED) {
        DrainRetired(scheduler);
    }
    if (retired.size() >= MAX_RETIRED) {
#else
    if (retired.size() == retired.capacity()) {
        DrainRetired(scheduler);
    }
    if (retired.size() == retired.capacity()) {
#endif
        u64 oldest = retired.front().tick;
        for (const Retired& item : retired) {
            if (item.tick < oldest) {
                oldest = item.tick;
            }
        }
#ifdef PS5_NATIVE
        if (oldest < scheduler.CurrentTick()) {
#endif
            { auto timer = Eden::Performance::VulkanTimer(11); scheduler.Wait(oldest); }
            DrainRetired(scheduler);
#ifdef PS5_NATIVE
        }
#endif
    }
    if (::Eden::DevVulkan::trace_pipelines) {
        static unsigned retires = 0;
        if (++retires <= 64) {
            char text[96];
            std::snprintf(text, sizeof(text), "retire #%u sparse=%d tick=%llu", retires,
                          int(bool(entry.sparse_handle)), (unsigned long long)scheduler.CurrentTick());
            ::Eden::Report("multirange", text);
        }
    }
#ifdef PS5_NATIVE
    // Grow storage before moving either Vulkan owner. A failed allocation
    // must not destroy the live handle via a temporary Retired object.
    auto& pending = retired.emplace_back();
    pending.handle = std::move(entry.sparse_handle);
    pending.gathered = std::move(entry.gathered);
    pending.tick = scheduler.CurrentTick();
#else
    retired.push_back(Retired{
        .handle = std::move(entry.sparse_handle),
        .gathered = std::move(entry.gathered),
        .tick = scheduler.CurrentTick(),
    });
#endif
}

void MultiRangeBufferCache::DrainRetired(Scheduler& scheduler) {
#ifdef PS5_NATIVE
    // A single conservative GPU completion snapshot avoids a driver query
    // for every retired allocation while the guest cache owner is active.
    if (retired.empty()) {
        return;
    }
    const u64 completed_tick = scheduler.GetMasterSemaphore().KnownGpuTick();
#endif
    size_t index = 0;
    while (index < retired.size()) {
#ifdef PS5_NATIVE
        if (retired[index].tick <= completed_tick) {
#else
        if (scheduler.IsFree(retired[index].tick)) {
#endif
            if (index + 1 != retired.size()) {
                retired[index] = std::move(retired.back());
            }
            retired.pop_back();
        } else {
            ++index;
        }
    }
}

MultiRangeRef MultiRangeBufferCache::Get(const Device& device, Scheduler& scheduler,
                                         MemoryAllocator& memory_allocator, u64 key,
                                         std::span<const MultiRangeSource> sources,
                                         VkDeviceSize total, bool require_sparse, bool force_gather) {
    if (sources.empty() || total == 0) {
        return MultiRangeRef{};
    }
    // Gathered fallbacks must obey the same destination bounds as sparse binds.
    // Reject an invalid source before allocating a GPU buffer or recording copies.
#ifdef PS5_NATIVE
    // A multi-range hit formerly scanned the same segments twice under the
    // buffer-cache mutex: bounds/handle validation, then FNV geometry hash.
    // Fuse both without changing hash order, invalid-input rejection or
    // the desktop implementation.
    u64 geometry = 0xcbf29ce484222325ULL;
    const auto mix_geometry = [&geometry](u64 value) {
        geometry ^= value;
        geometry *= 0x100000001b3ULL;
    };
#endif
    VkDeviceSize covered = 0;
    for (const MultiRangeSource& source : sources) {
        if (source.handle == VK_NULL_HANDLE || source.size == 0 ||
            source.size > total - covered ||
            source.offset > std::numeric_limits<VkDeviceSize>::max() - source.size) {
            return MultiRangeRef{};
        }
#ifdef PS5_NATIVE
        mix_geometry(u64(source.handle));
        mix_geometry(u64(source.memory));
        mix_geometry(u64(source.memory_offset));
        mix_geometry(u64(source.memory_type));
        mix_geometry(u64(source.offset));
        mix_geometry(u64(source.size));
#endif
        covered += source.size;
    }
    // The logical binding is an exact concatenation of source ranges.
    // A trailing hole would expose uninitialized gathered bytes or unbound sparse pages.
    if (covered != total) {
        return MultiRangeRef{};
    }
    if (!retired.empty()) {
        DrainRetired(scheduler);
    }
    // A writable SSBO cannot use a gathered copy: it would lose GPU
    // writes to the original guest pages. Refuse an incompatible sparse
    // layout before hashing, allocating or evicting cached owners.
    if ((require_sparse && force_gather) ||
        (require_sparse && !CanBindSparse(sources))) {
        return MultiRangeRef{};
    }
#ifndef PS5_NATIVE
    const u64 geometry = HashSources(sources);
#else
    // geometry was computed in the validation walk above.
#endif
#ifdef PS5_NATIVE
    const auto it = entries.find(key);
    // A sparse binding reads its original backing memory directly. Guest
    // write ticks cannot stale it, unlike the gathered copy. Skip the
    // second source walk and dirty-state bookkeeping on a sparse cache hit.
    if (it != entries.end() && it->second.geometry == geometry &&
        it->second.size == total && it->second.sparse_handle &&
        !force_gather && !it->second.indirect_usage) {
        const Entry& entry = it->second;
        return MultiRangeRef{
            .handle = *entry.sparse_handle,
            .address = entry.address,
            .size = entry.size,
            .sparse = true,
            .needs_gather = false,
        };
    }
    // A new sparse allocation references guest backing directly; its content
    // hash has no consumer. Compute the hash on cache hits that may gather.
    const bool same_geometry = it != entries.end() &&
        it->second.geometry == geometry && it->second.size == total &&
        it->second.indirect_usage == force_gather;
    const u64 content = same_geometry ? HashContent(sources) : 0;
#else
    const u64 content = HashContent(sources);
    const auto it = entries.find(key);
#endif
    if (it != entries.end() && it->second.geometry == geometry && it->second.size == total &&
        it->second.indirect_usage == force_gather) {
        Entry& entry = it->second;
        // An earlier read-only bind may have cached a gather when sparse
        // creation failed temporarily. Upgrade to a real sparse alias on a
        // later writable bind. The old gather stays live if CreateSparse
        // fails, and is retired under the scheduler's GPU tick only AFTER
        // the replacement has been successfully bound.
        if (require_sparse && !entry.sparse_handle) {
            SparseBuffer replacement = CreateSparse(device, scheduler, sources, total);
            if (!replacement) {
                return MultiRangeRef{};
            }
            RetireEntry(scheduler, entry);
            entry.sparse_handle = std::move(replacement);
            entry.address = device.IsBufferDeviceAddressSupported()
                                ? device.GetLogical().GetBufferDeviceAddress(*entry.sparse_handle)
                                : 0;
            entry.dirty = false;
        }
        if (entry.content != content) {
            entry.content = content;
            entry.dirty = true;
        }
        MultiRangeRef ref{
            .handle = *entry.sparse_handle,
            .address = entry.address,
            .size = entry.size,
            .sparse = true,
            .needs_gather = false,
        };
        if (!entry.sparse_handle) {
            ref.handle = *entry.gathered;
            ref.sparse = false;
            ref.needs_gather = entry.dirty;
        }
        return ref;
    }
    if (it != entries.end()) {
        RetireEntry(scheduler, it->second);
        entries.erase(it);
    }

    Entry entry{};
    entry.geometry = geometry;
    entry.content = content;
    entry.indirect_usage = force_gather;
    entry.size = total;
    // Both sparse and gathered bindings keep their source owners. Otherwise
    // DropOwner cannot retire a gathered buffer after its input is destroyed.
    entry.owners.reserve(sources.size());
    for (const MultiRangeSource& source : sources) {
#ifdef PS5_NATIVE
        // The retirement lookup only tests ownership membership. Repeated
        // contiguous segments of the same VkBuffer do not need duplicate
        // owner entries (common with sparse/tiled guest buffer slices).
        if (!entry.owners.empty() && entry.owners.back() == source.handle) {
            continue;
        }
#endif
        entry.owners.push_back(source.handle);
    }
    if (!force_gather && CanBindSparse(sources)) {
        entry.sparse_handle = CreateSparse(device, scheduler, sources, total);
    }
    // Sparse device-memory binding can fail even with compatible sources.
    // The usual gathered fallback is read-only and MUST NOT be allocated or
    // inserted for a writable descriptor that cannot scatter back.
    if (require_sparse && !entry.sparse_handle) {
        return MultiRangeRef{};
    }
    if (!entry.sparse_handle) {
#ifdef PS5_NATIVE
        // Sparse allocation was unavailable: capture write ticks for the
        // newly created gathered buffer before it enters the reuse cache.
        entry.content = HashContent(sources);
#endif
        VkBufferUsageFlags flags = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                   VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        if (force_gather) {
            // Gathered guest index streams require INDEX_BUFFER usage on PS5 too.
            flags |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                     VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
        }
        if (device.IsBufferDeviceAddressSupported()) {
            flags |= VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
        }
        const VkBufferCreateInfo gather_ci{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .pNext = nullptr,
            .flags = 0,
            .size = total,
            .usage = flags,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .pQueueFamilyIndices = nullptr,
        };
        entry.gathered = memory_allocator.CreateBuffer(gather_ci, MemoryUsage::DeviceLocal);
        entry.dirty = true;
    }
#ifdef PS5_NATIVE
    // A failed gathered fallback must not query a device address for a null
    // VkBuffer or cache an invalid entry. Let the caller take its safe path.
    if (!entry.sparse_handle && !entry.gathered) {
        return MultiRangeRef{};
    }
#endif
    if (device.IsBufferDeviceAddressSupported()) {
        VkBuffer address_handle = *entry.sparse_handle;
        if (!entry.sparse_handle) {
            address_handle = *entry.gathered;
        }
        entry.address = device.GetLogical().GetBufferDeviceAddress(address_handle);
    }

    MultiRangeRef ref{
        .handle = *entry.sparse_handle,
        .address = entry.address,
        .size = entry.size,
        .sparse = true,
        .needs_gather = false,
    };
    if (!entry.sparse_handle) {
        ref.handle = *entry.gathered;
        ref.sparse = false;
        ref.needs_gather = true;
    }
    if (::Eden::DevVulkan::trace_pipelines) {
        static unsigned created = 0;
        if (++created <= 256) {
            char text[192];
            std::snprintf(text, sizeof(text), "new #%u key=%llx total=%llu sources=%zu sparse=%d addr=%llx",
                          created, (unsigned long long)key, (unsigned long long)total, sources.size(),
                          int(bool(entry.sparse_handle)), (unsigned long long)entry.address);
            ::Eden::Report("multirange", text);
        }
    }
    entries.emplace(key, std::move(entry));
    return ref;
}

void MultiRangeBufferCache::MarkGathered(u64 key) {
    if (auto const it = entries.find(key); it != entries.end()) {
        it->second.dirty = false;
    }
}

void MultiRangeBufferCache::DropOwner(Scheduler& scheduler, VkBuffer owner) {
    if (owner == VK_NULL_HANDLE) {
        return;
    }
    for (auto it = entries.begin(); it != entries.end();) {
        Entry& entry = it->second;
        bool owned = false;
        for (const VkBuffer handle : entry.owners) {
            if (handle == owner) {
                owned = true;
                break;
            }
        }
        if (!owned) {
            ++it;
            continue;
        }
        RetireEntry(scheduler, entry);
        it = entries.erase(it);
    }
}

void MultiRangeBufferCache::Invalidate(u64 key) {
    if (auto const it = entries.find(key); it != entries.end()) {
        it->second.dirty = true;
    }
}

} // namespace Vulkan
