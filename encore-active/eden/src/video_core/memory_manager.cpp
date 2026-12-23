// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <atomic>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/logging.h"
#include "core/core.h"
#include "core/native_renderer_lifetime.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_process.h"
#include "video_core/guest_memory.h"
#include "video_core/host1x/host1x.h"
#include "video_core/invalidation_accumulator.h"
#include "video_core/memory_manager.h"
#include "native_paged_scalar.h"
#include "native_gpu_page_remap.h"
#ifdef EDEN_NS2_GPU_RANGE_BATCH
#include "video_core/ns2_egl_gpu_range_batch.h"
#endif
#include "video_core/rasterizer_interface.h"
#include "video_core/renderer_base.h"
#include "video_core/texture_cache/util.h"

namespace Tegra {
using Tegra::Memory::GuestMemoryFlags;

namespace {
// Shared revision is conservative: a GPU page-table mutation invalidates
// every thread's cached contiguous-range answer, across all NS1/NS2 guests.
// Source-generation ID also prevents aliasing a reused MemoryManager address.
// A deliberately global revision avoids changing the upstream class ABI.
std::atomic<u64> gpu_page_table_revision{1};
} // namespace

std::atomic<size_t> MemoryManager::unique_identifier_generator{};

MemoryManager::MemoryManager(Core::System& system_, MaxwellDeviceMemoryManager& memory_, u64 address_space_bits_, GPUVAddr split_address_, u64 big_page_bits_, u64 page_bits_)
    : system{system_}, memory{memory_}, address_space_bits{address_space_bits_}
    , split_address{split_address_}, page_bits{page_bits_}, big_page_bits{big_page_bits_}
    , entries{}, big_entries{}
    , page_table{address_space_bits, address_space_bits + page_bits - 38, page_bits != big_page_bits ? page_bits : 0}
    , kind_map{PTEKind::INVALID}, unique_identifier{unique_identifier_generator.fetch_add(1, std::memory_order_acq_rel)}
    , accumulator{}
{
    address_space_size = 1ULL << address_space_bits;
    page_size = 1ULL << page_bits;
    page_mask = page_size - 1ULL;
    big_page_size = 1ULL << big_page_bits;
    big_page_mask = big_page_size - 1ULL;
    const u64 page_table_bits = address_space_bits - page_bits;
    const u64 big_page_table_bits = address_space_bits - big_page_bits;
    const u64 page_table_size = 1ULL << page_table_bits;
    const u64 big_page_table_size = 1ULL << big_page_table_bits;
    page_table_mask = page_table_size - 1;
    big_page_table_mask = big_page_table_size - 1;

    big_page_table_dev.ResizeAndClear(big_page_table_size);
    big_entries.resize(big_page_table_size / 32, 0);
    big_page_continuous.resize(big_page_table_size / continuous_bits, 0);
    entries.resize(page_table_size / 32, 0);
}

MemoryManager::MemoryManager(Core::System& system_, u64 address_space_bits_, GPUVAddr split_address_, u64 big_page_bits_, u64 page_bits_)
    : MemoryManager(system_, system_.Host1x().MemoryManager(), address_space_bits_, split_address_, big_page_bits_, page_bits_)
{}

void MemoryManager::SetNativeSyncpointShim(GPUVAddr address) {
    native_syncpoint_stride.store(sizeof(u32), std::memory_order_relaxed);
    native_syncpoint_shim.store(address, std::memory_order_release);
}

void MemoryManager::SetNativePagedSyncpointShim(GPUVAddr address) {
    // The address-space owner installs this geometry once, before the
    // channel can consume it. Publish stride before the release-store base.
    native_syncpoint_stride.store(NativePagedSyncpointStride, std::memory_order_relaxed);
    native_syncpoint_shim.store(address, std::memory_order_release);
}

MemoryManager::~MemoryManager() = default;

MemoryManager::EntryType MemoryManager::GetEntry(size_t position, bool is_big_page) const {
    if (is_big_page) {
        position = position >> big_page_bits;
        const u64 entry_mask = big_entries[position / 32];
        const size_t sub_index = position % 32;
        return static_cast<EntryType>((entry_mask >> (2 * sub_index)) & 0x03ULL);
    } else {
        position = position >> page_bits;
        const u64 entry_mask = entries[position / 32];
        const size_t sub_index = position % 32;
        return static_cast<EntryType>((entry_mask >> (2 * sub_index)) & 0x03ULL);
    }
}

void MemoryManager::SetEntry(size_t position, MemoryManager::EntryType entry, bool is_big_page) {
    if (is_big_page) {
        position = position >> big_page_bits;
        const u64 entry_mask = big_entries[position / 32];
        const size_t sub_index = position % 32;
        big_entries[position / 32] =
            (~(3ULL << sub_index * 2) & entry_mask) | (static_cast<u64>(entry) << sub_index * 2);
    } else {
        position = position >> page_bits;
        const u64 entry_mask = entries[position / 32];
        const size_t sub_index = position % 32;
        entries[position / 32] =
            (~(3ULL << sub_index * 2) & entry_mask) | (static_cast<u64>(entry) << sub_index * 2);
    }
}

PTEKind MemoryManager::GetPageKind(GPUVAddr gpu_addr) const {
    std::unique_lock<std::mutex> lock(guard);
    return kind_map.GetValueAt(gpu_addr);
}

inline bool MemoryManager::IsBigPageContinuous(size_t big_page_index) const {
    const u64 entry_mask = big_page_continuous[big_page_index / continuous_bits];
    const size_t sub_index = big_page_index % continuous_bits;
    return ((entry_mask >> sub_index) & 0x1ULL) != 0;
}

inline void MemoryManager::SetBigPageContinuous(size_t big_page_index, bool value) {
    const u64 continuous_mask = big_page_continuous[big_page_index / continuous_bits];
    const size_t sub_index = big_page_index % continuous_bits;
    big_page_continuous[big_page_index / continuous_bits] =
        (~(1ULL << sub_index) & continuous_mask) | (value ? 1ULL << sub_index : 0);
}

GPUVAddr MemoryManager::PageTableOp(GPUVAddr gpu_addr, [[maybe_unused]] DAddr dev_addr, size_t size, PTEKind kind, MemoryManager::EntryType entry_type) {
    // Do not publish out-of-range GPU PTEs, even for a caller that bypasses
    // the ioctl layer's range validation. Match Eglantine's native guard.
    if (size != 0 && (gpu_addr >= address_space_size || size > address_space_size - gpu_addr)) {
        LOG_ERROR(HW_GPU, "GPU mapping {:#x}+{:#x} is outside the {:#x}-byte address space",
                  gpu_addr, size, address_space_size);
        return gpu_addr;
    }
    // Invalidate prior cached ranges BEFORE the first mapping update.
    gpu_page_table_revision.fetch_add(1, std::memory_order_release);
    [[maybe_unused]] u64 remaining_size{size};
    if (entry_type == EntryType::Mapped) {
        page_table.ReserveRange(gpu_addr, size);
    }
    // Cache eviction can write GPU-dirty data to the OLD physical backing.
    // Never update a PTE before notifying the rasterizer about its retirement.
    const auto notify_changed = [this](GPUVAddr address, u64 length) {
        const ::Eden::NativeRendererLifetime::MappingCallbackLease lease;
        if (!lease || !rasterizer) return; // Still update software PTEs below.
        rasterizer->ModifyGPUMemory(unique_identifier, address, length);
    };
#ifdef EDEN_NS2_GPU_RANGE_BATCH
    Eden::NS2::GpuMemory::ChangedPageRuns changed_runs(page_size);
#endif
    for (u64 offset{}; offset < size; offset += page_size) {
        const GPUVAddr current_gpu_addr = gpu_addr + offset;
        const auto current_entry_type = GetEntry(current_gpu_addr, false);
        const auto page_index = PageEntryIndex(current_gpu_addr, false);
        const u32 previous_page = current_entry_type == EntryType::Mapped &&
                                          entry_type == EntryType::Mapped
                                      ? page_table[page_index] : 0;
        const u32 replacement_page = entry_type == EntryType::Mapped
                                         ? static_cast<u32>((dev_addr + offset) >> cpu_page_bits)
                                         : 0;
        // A native kind change can reinterpret the same physical page. Retire
        // the old cache owner while both the PTE and the old kind are visible.
        // The lookup is only needed for Mapped -> Mapped with unchanged backing.
        const bool mapping_changed = Eden::GpuMemory::NeedsRasterizerUnmap(
            current_entry_type, entry_type, EntryType::Mapped, previous_page, replacement_page) ||
            (current_entry_type == EntryType::Mapped && entry_type == EntryType::Mapped &&
             GetPageKind(current_gpu_addr) != kind);
#ifdef EDEN_NS2_GPU_RANGE_BATCH
        changed_runs.Record(current_gpu_addr, mapping_changed, notify_changed);
#else
        if (mapping_changed) notify_changed(current_gpu_addr, page_size);
#endif
    }
#ifdef EDEN_NS2_GPU_RANGE_BATCH
    changed_runs.Flush(notify_changed);
#endif
    // All old mappings have been evicted before any page-table mutation.
    for (u64 offset{}; offset < size; offset += page_size) {
        const GPUVAddr current_gpu_addr = gpu_addr + offset;
        SetEntry(current_gpu_addr, entry_type, false);
        if (entry_type == EntryType::Mapped) {
            page_table[PageEntryIndex(current_gpu_addr, false)] =
                static_cast<u32>((dev_addr + offset) >> cpu_page_bits);
        }
        remaining_size -= page_size;
    }
    {
        std::unique_lock<std::mutex> lock(guard);
        kind_map.Map(gpu_addr, gpu_addr + size, kind);
    }
    gpu_page_table_revision.fetch_add(1, std::memory_order_release);
    return gpu_addr;
}

GPUVAddr MemoryManager::BigPageTableOp(GPUVAddr gpu_addr, [[maybe_unused]] DAddr dev_addr, size_t size, PTEKind kind, MemoryManager::EntryType entry_type) {
    // Do not publish out-of-range GPU PTEs, even for a caller that bypasses
    // the ioctl layer's range validation. Match Eglantine's native guard.
    if (size != 0 && (gpu_addr >= address_space_size || size > address_space_size - gpu_addr)) {
        LOG_ERROR(HW_GPU, "GPU mapping {:#x}+{:#x} is outside the {:#x}-byte address space",
                  gpu_addr, size, address_space_size);
        return gpu_addr;
    }
    // Invalidate prior cached ranges BEFORE the first mapping update.
    gpu_page_table_revision.fetch_add(1, std::memory_order_release);
    [[maybe_unused]] u64 remaining_size{size};
    // Evict dirty GPU cache owners before switching the underlying big PTE.
    const auto notify_changed = [this](GPUVAddr address, u64 length) {
        const ::Eden::NativeRendererLifetime::MappingCallbackLease lease;
        if (!lease || !rasterizer) return; // Still update software PTEs below.
        rasterizer->ModifyGPUMemory(unique_identifier, address, length);
    };
#ifdef EDEN_NS2_GPU_RANGE_BATCH
    Eden::NS2::GpuMemory::ChangedPageRuns changed_runs(big_page_size);
#endif
    for (u64 offset{}; offset < size; offset += big_page_size) {
        const GPUVAddr current_gpu_addr = gpu_addr + offset;
        const auto current_entry_type = GetEntry(current_gpu_addr, true);
        const auto page_index = PageEntryIndex(current_gpu_addr, true);
        const u32 previous_page = current_entry_type == EntryType::Mapped &&
                                          entry_type == EntryType::Mapped
                                      ? big_page_table_dev[page_index] : 0;
        const u32 replacement_page = entry_type == EntryType::Mapped
                                         ? static_cast<u32>((dev_addr + offset) >> cpu_page_bits)
                                         : 0;
        // A native kind change can reinterpret the same physical page. Retire
        // the old cache owner while both the PTE and the old kind are visible.
        // The lookup is only needed for Mapped -> Mapped with unchanged backing.
        const bool mapping_changed = Eden::GpuMemory::NeedsRasterizerUnmap(
            current_entry_type, entry_type, EntryType::Mapped, previous_page, replacement_page) ||
            (current_entry_type == EntryType::Mapped && entry_type == EntryType::Mapped &&
             GetPageKind(current_gpu_addr) != kind);
#ifdef EDEN_NS2_GPU_RANGE_BATCH
        changed_runs.Record(current_gpu_addr, mapping_changed, notify_changed);
#else
        if (mapping_changed) notify_changed(current_gpu_addr, big_page_size);
#endif
    }
#ifdef EDEN_NS2_GPU_RANGE_BATCH
    changed_runs.Flush(notify_changed);
#endif
    // Commit big-page backing only after the old cache owner has retired.
    for (u64 offset{}; offset < size; offset += big_page_size) {
        const GPUVAddr current_gpu_addr = gpu_addr + offset;
        SetEntry(current_gpu_addr, entry_type, true);
        if (entry_type == EntryType::Mapped) {
            const DAddr current_dev_addr = dev_addr + offset;
            const auto index = PageEntryIndex(current_gpu_addr, true);
            big_page_table_dev.Set(index,
                static_cast<u32>(current_dev_addr >> cpu_page_bits));
            const bool is_continuous = ([&] {
                uintptr_t base_ptr{
                    reinterpret_cast<uintptr_t>(memory.GetPointer<u8>(current_dev_addr))};
                if (base_ptr == 0) {
                    return false;
                }
                for (DAddr start_cpu = current_dev_addr + page_size;
                     start_cpu < current_dev_addr + big_page_size; start_cpu += page_size) {
                    base_ptr += page_size;
                    auto next_ptr = reinterpret_cast<uintptr_t>(memory.GetPointer<u8>(start_cpu));
                    if (next_ptr == 0 || base_ptr != next_ptr) {
                        return false;
                    }
                }
                return true;
            })();
            SetBigPageContinuous(index, is_continuous);
        }
        remaining_size -= big_page_size;
    }
    {
        std::unique_lock<std::mutex> lock(guard);
        kind_map.Map(gpu_addr, gpu_addr + size, kind);
    }
    gpu_page_table_revision.fetch_add(1, std::memory_order_release);
    return gpu_addr;
}

void MemoryManager::BindRasterizer(VideoCore::RasterizerInterface* rasterizer_) {
    rasterizer = rasterizer_;
}

GPUVAddr MemoryManager::Map(GPUVAddr gpu_addr, DAddr dev_addr, std::size_t size, PTEKind kind, bool is_big_pages) {
    if (is_big_pages)
        return BigPageTableOp(gpu_addr, dev_addr, size, kind, EntryType::Mapped);
    return PageTableOp(gpu_addr, dev_addr, size, kind, EntryType::Mapped);
}

GPUVAddr MemoryManager::MapSparse(GPUVAddr gpu_addr, std::size_t size, bool is_big_pages) {
    if (is_big_pages)
        return BigPageTableOp(gpu_addr, 0, size, PTEKind::INVALID, EntryType::Reserved);
    return PageTableOp(gpu_addr, 0, size, PTEKind::INVALID, EntryType::Reserved);
}

void MemoryManager::Unmap(GPUVAddr gpu_addr, std::size_t size) {
    // Malformed sparse unmaps must not traverse or invalidate PTEs outside
    // this process's configured 40/49-bit GPU VA allocation.
    if (size == 0 || gpu_addr >= address_space_size ||
        size > address_space_size - gpu_addr) {
        return;
    }
    GetSubmappedRangeImpl<false>(gpu_addr, size, page_stash);

    {
        const ::Eden::NativeRendererLifetime::MappingCallbackLease lease;
        if (lease && rasterizer)
        for (const auto& [map_addr, map_size] : page_stash) {
            rasterizer->UnmapMemory(map_addr, map_size);
        }
    }
    page_stash.clear();

    BigPageTableOp(gpu_addr, 0, size, PTEKind::INVALID, EntryType::Free);
    PageTableOp(gpu_addr, 0, size, PTEKind::INVALID, EntryType::Free);
}

std::optional<DAddr> MemoryManager::GpuToCpuAddress(GPUVAddr gpu_addr) const {
    if (!IsWithinGPUAddressRange(gpu_addr)) [[unlikely]] {
        return std::nullopt;
    }
    const auto big_entry = GetEntry(gpu_addr, true);
    if (big_entry != EntryType::Mapped) [[unlikely]] {
        // Match the block walker: a reserved big PTE masks old small PTEs.
        if (big_entry == EntryType::Reserved || GetEntry(gpu_addr, false) != EntryType::Mapped)
            return std::nullopt;
        const DAddr dev_addr_base = DAddr(page_table[PageEntryIndex(gpu_addr, false)]) << cpu_page_bits;
        return dev_addr_base + (gpu_addr & page_mask);
    }
    const DAddr dev_addr_base = DAddr(big_page_table_dev[PageEntryIndex(gpu_addr, true)]) << cpu_page_bits;
    return dev_addr_base + (gpu_addr & big_page_mask);
}

std::optional<DAddr> MemoryManager::GpuToCpuAddress(GPUVAddr addr, std::size_t size) const {
    // Reject invalid guest VA before any page-table walk. In particular,
    // addr + size + page_size - 1 must never wrap on a malicious span.
    if (size == 0 || addr >= address_space_size ||
        size > address_space_size - addr)
        return std::nullopt;
    size_t page_index{addr >> page_bits};
    const size_t page_last{((addr + size - 1) >> page_bits) + 1};
    while (page_index < page_last) {
        const auto page_addr{GpuToCpuAddress(page_index << page_bits)};
        if (page_addr) {
            return page_addr;
        }
        ++page_index;
    }
    return std::nullopt;
}

template <typename T>
T MemoryManager::Read(GPUVAddr addr) const {
    const GPUVAddr shim = native_syncpoint_shim.load(std::memory_order_acquire);
    if (shim != 0 && addr >= shim) {
        const u64 stride = GetNativeSyncpointShimStride();
        const u64 shim_bytes = u64{NumNativeShimSyncpoints} * stride;
        const u64 offset = addr - shim;
        if (offset < shim_bytes && sizeof(T) <= shim_bytes - offset) {
            if constexpr (sizeof(T) == sizeof(u32)) {
                if (offset % stride == 0) {
                    return static_cast<T>(system.Host1x().GetSyncpointManager()
                        .GetNativeShimSyncpointValue(static_cast<u32>(offset / stride)));
                }
            }
            T shim_value{};
            ReadBlockUnsafe(addr, &shim_value, sizeof(T));
            return shim_value;
        }
    }

    T value{};
    // The physical backing of consecutive guest GPU 4 KiB pages need not
    // be contiguous. This shared NS1/NS2 owner preserves the single-page
    // fast path while translating cross-page scalars one page at a time.
    if (Eden::GpuScalar::Read(addr, value, [this](u64 gpu_addr) {
            return GetPointer(gpu_addr);
        }))
        return value;
    ASSERT(false);
    return {};
}

template <typename T>
void MemoryManager::Write(GPUVAddr addr, T data) {
    // Resolve both physical pages before writing any bytes. A missing
    // trailing page is a refused write, never a partial/cross-allocation
    // modification of another guest resource.
    if (Eden::GpuScalar::Write(addr, data, [this](u64 gpu_addr) {
            return GetPointer(gpu_addr);
        }))
        return;
    ASSERT(false);
}

template u8 MemoryManager::Read<u8>(GPUVAddr addr) const;
template u16 MemoryManager::Read<u16>(GPUVAddr addr) const;
template u32 MemoryManager::Read<u32>(GPUVAddr addr) const;
template u64 MemoryManager::Read<u64>(GPUVAddr addr) const;
template void MemoryManager::Write<u8>(GPUVAddr addr, u8 data);
template void MemoryManager::Write<u16>(GPUVAddr addr, u16 data);
template void MemoryManager::Write<u32>(GPUVAddr addr, u32 data);
template void MemoryManager::Write<u64>(GPUVAddr addr, u64 data);

u8* MemoryManager::GetPointer(GPUVAddr gpu_addr) {
    const auto address{GpuToCpuAddress(gpu_addr)};
    if (!address) {
        return {};
    }

    return memory.GetPointer<u8>(*address);
}

const u8* MemoryManager::GetPointer(GPUVAddr gpu_addr) const {
    const auto address{GpuToCpuAddress(gpu_addr)};
    if (!address) {
        return {};
    }

    return memory.GetPointer<u8>(*address);
}

#if defined(_MSC_VER) && !defined(__clang__) // no need for gcc / clang but msvc's compiler is more conservative with inlining.
#pragma inline_recursion(on)
#endif

template <typename FuncMapped, typename FuncReserved, typename FuncUnmapped>
inline void MemoryManager::MemoryOperation(GPUVAddr gpu_src_addr, std::size_t size, bool is_big_page, FuncMapped&& func_mapped, FuncReserved&& func_reserved, FuncUnmapped&& func_unmapped) const {
    // Every mapped/unmapped guest region traverses this common PTE walker.
    // Neither a wrapped 64-bit range nor a span past the configured 40/49-bit
    // guest VA limit may probe the backing page table, even via SafeRead.
    if (size == 0 || gpu_src_addr >= address_space_size ||
        size > address_space_size - gpu_src_addr) return;
    using FuncMappedReturn =
        typename std::invoke_result<FuncMapped, std::size_t, std::size_t, std::size_t>::type;
    using FuncReservedReturn =
        typename std::invoke_result<FuncReserved, std::size_t, std::size_t, std::size_t>::type;
    using FuncUnmappedReturn =
        typename std::invoke_result<FuncUnmapped, std::size_t, std::size_t, std::size_t>::type;
    static constexpr bool BOOL_BREAK_MAPPED = std::is_same_v<FuncMappedReturn, bool>;
    static constexpr bool BOOL_BREAK_RESERVED = std::is_same_v<FuncReservedReturn, bool>;
    static constexpr bool BOOL_BREAK_UNMAPPED = std::is_same_v<FuncUnmappedReturn, bool>;
    u64 used_page_size;
    u64 used_page_mask;
    u64 used_page_bits;
    if (is_big_page) {
        used_page_size = big_page_size;
        used_page_mask = big_page_mask;
        used_page_bits = big_page_bits;
    } else {
        used_page_size = page_size;
        used_page_mask = page_mask;
        used_page_bits = page_bits;
    }
    std::size_t remaining_size{size};
    std::size_t page_index{gpu_src_addr >> used_page_bits};
    std::size_t page_offset{gpu_src_addr & used_page_mask};
    GPUVAddr current_address = gpu_src_addr;

    while (remaining_size > 0) {
        const std::size_t copy_amount{
            (std::min)(static_cast<std::size_t>(used_page_size) - page_offset, remaining_size)};
        auto entry = GetEntry(current_address, is_big_page);
        if (entry == EntryType::Mapped) [[likely]] {
            if constexpr (BOOL_BREAK_MAPPED) {
                if (func_mapped(page_index, page_offset, copy_amount)) {
                    return;
                }
            } else {
                func_mapped(page_index, page_offset, copy_amount);
            }

        } else if (entry == EntryType::Reserved) {
            if constexpr (BOOL_BREAK_RESERVED) {
                if (func_reserved(page_index, page_offset, copy_amount)) {
                    return;
                }
            } else {
                func_reserved(page_index, page_offset, copy_amount);
            }

        } else [[unlikely]] {
            if constexpr (BOOL_BREAK_UNMAPPED) {
                if (func_unmapped(page_index, page_offset, copy_amount)) {
                    return;
                }
            } else {
                func_unmapped(page_index, page_offset, copy_amount);
            }
        }
        page_index++;
        page_offset = 0;
        remaining_size -= copy_amount;
        current_address += copy_amount;
    }
}

void MemoryManager::ReadBlockImpl(GPUVAddr gpu_src_addr, void* dest_buffer, std::size_t size, [[maybe_unused]] VideoCommon::CacheType which, bool unsafe) const {
    // Invalid GPU command spans follow the existing unmapped-read contract:
    // return zero bytes without visiting an out-of-range PTE or stale page.
    if (size == 0) return;
    if (gpu_src_addr >= address_space_size ||
        size > address_space_size - gpu_src_addr) {
        std::memset(dest_buffer, 0, size);
        return;
    }

    // The virtual shim has no writable guest/device RAM backing. Each
    // stride exposes one real Host1x u32 counter; padding is reserved zero.
    const GPUVAddr shim = native_syncpoint_shim.load(std::memory_order_acquire);
    if (shim != 0 && gpu_src_addr >= shim) {
        const std::size_t stride = GetNativeSyncpointShimStride();
        const u64 shim_bytes = u64{NumNativeShimSyncpoints} * stride;
        u64 rel = gpu_src_addr - shim;
        if (rel < shim_bytes && size <= shim_bytes - rel) {
            auto* out = static_cast<u8*>(dest_buffer);
            std::size_t remaining = size;
            while (remaining != 0) {
                const std::size_t in_stride = static_cast<std::size_t>(rel % stride);
                const std::size_t amount = (std::min)(remaining, stride - in_stride);
                std::size_t copied = 0;
                if (in_stride < sizeof(u32)) {
                    const u32 value = system.Host1x().GetSyncpointManager()
                        .GetNativeShimSyncpointValue(static_cast<u32>(rel / stride));
                    copied = (std::min)(amount, sizeof(u32) - in_stride);
                    std::memcpy(out, reinterpret_cast<const u8*>(&value) + in_stride, copied);
                }
                if (copied < amount)
                    std::memset(out + copied, 0, amount - copied);
                out += amount;
                rel += amount;
                remaining -= amount;
            }
            return;
        }
    }
    auto set_to_zero = [&]([[maybe_unused]] std::size_t page_index, [[maybe_unused]] std::size_t offset, std::size_t copy_amount) {
        std::memset(dest_buffer, 0, copy_amount);
        dest_buffer = static_cast<u8*>(dest_buffer) + copy_amount;
    };
    auto mapped_normal = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base = (DAddr(page_table[page_index]) << cpu_page_bits) + offset;
        if (!unsafe) {
            rasterizer->FlushRegion(dev_addr_base, copy_amount, which);
        }
        // GPU PTE mapping alone does not prove that the device manager's
        // 4 KiB backing pages are physically contiguous. Preserve the fast
        // memcpy only when its own current continuity tracker proves it.
        const u8* physical = memory.GetSpan(dev_addr_base, copy_amount);
        if (physical)
            std::memcpy(dest_buffer, physical, copy_amount);
        else
            memory.ReadBlockUnsafe(dev_addr_base, dest_buffer, copy_amount);
        dest_buffer = static_cast<u8*>(dest_buffer) + copy_amount;
    };
    auto mapped_big = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base = (DAddr(big_page_table_dev[page_index]) << cpu_page_bits) + offset;
        if (!unsafe) {
            rasterizer->FlushRegion(dev_addr_base, copy_amount, which);
        }
        // Both GPU big-page AND physical backing continuity are required.
        // A GPU-contiguous allocation can still be backed by disjoint
        // device pages after process remaps; use the device walker then.
        const u8* physical = IsBigPageContinuous(page_index)
            ? memory.GetSpan(dev_addr_base, copy_amount) : nullptr;
        if (physical)
            std::memcpy(dest_buffer, physical, copy_amount);
        else
            memory.ReadBlockUnsafe(dev_addr_base, dest_buffer, copy_amount);
        dest_buffer = static_cast<u8*>(dest_buffer) + copy_amount;
    };
    auto read_short_pages = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        GPUVAddr base = (page_index << big_page_bits) + offset;
        MemoryOperation(base, copy_amount, false, mapped_normal, set_to_zero, set_to_zero);
    };
    MemoryOperation(gpu_src_addr, size, true, mapped_big, set_to_zero, read_short_pages);
}

void MemoryManager::ReadBlock(GPUVAddr gpu_src_addr, void* dest_buffer, std::size_t size, VideoCommon::CacheType which) const {
    ReadBlockImpl(gpu_src_addr, dest_buffer, size, which, false);
}

void MemoryManager::ReadBlockUnsafe(GPUVAddr gpu_src_addr, void* dest_buffer, const std::size_t size) const {
    ReadBlockImpl(gpu_src_addr, dest_buffer, size, VideoCommon::CacheType::None, true);
}

void MemoryManager::WriteBlockImpl(GPUVAddr gpu_dest_addr, const void* src_buffer, std::size_t size, [[maybe_unused]] VideoCommon::CacheType which, bool unsafe) {
    auto just_advance = [&]([[maybe_unused]] std::size_t page_index, [[maybe_unused]] std::size_t offset, std::size_t copy_amount) {
        src_buffer = static_cast<const u8*>(src_buffer) + copy_amount;
    };
    auto mapped_normal = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base = (DAddr(page_table[page_index]) << cpu_page_bits) + offset;
        if (!unsafe) {
            rasterizer->InvalidateRegion(dev_addr_base, copy_amount, which);
        }
        u8* physical = memory.GetSpan(dev_addr_base, copy_amount);
        if (physical)
            std::memcpy(physical, src_buffer, copy_amount);
        else
            memory.WriteBlockUnsafe(dev_addr_base, src_buffer, copy_amount);
        src_buffer = static_cast<const u8*>(src_buffer) + copy_amount;
    };
    auto mapped_big = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base = (DAddr(big_page_table_dev[page_index]) << cpu_page_bits) + offset;
        if (!unsafe) {
            rasterizer->InvalidateRegion(dev_addr_base, copy_amount, which);
        }
        u8* physical = IsBigPageContinuous(page_index)
            ? memory.GetSpan(dev_addr_base, copy_amount) : nullptr;
        if (physical)
            std::memcpy(physical, src_buffer, copy_amount);
        else
            memory.WriteBlockUnsafe(dev_addr_base, src_buffer, copy_amount);
        src_buffer = static_cast<const u8*>(src_buffer) + copy_amount;
    };
    auto write_short_pages = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        GPUVAddr base = (page_index << big_page_bits) + offset;
        MemoryOperation(base, copy_amount, false, mapped_normal, just_advance, just_advance);
    };
    MemoryOperation(gpu_dest_addr, size, true, mapped_big, just_advance, write_short_pages);
}

void MemoryManager::WriteBlock(GPUVAddr gpu_dest_addr, const void* src_buffer, std::size_t size, VideoCommon::CacheType which) {
    WriteBlockImpl(gpu_dest_addr, src_buffer, size, which, false);
}

void MemoryManager::WriteBlockUnsafe(GPUVAddr gpu_dest_addr, const void* src_buffer, std::size_t size) {
    WriteBlockImpl(gpu_dest_addr, src_buffer, size, VideoCommon::CacheType::None, true);
}

void MemoryManager::WriteBlockCached(GPUVAddr gpu_dest_addr, const void* src_buffer, std::size_t size) {
    // A refused write must not queue a dirty interval with a wrapping address.
    if (size == 0 || gpu_dest_addr >= address_space_size ||
        size > address_space_size - gpu_dest_addr) return;
    WriteBlockImpl(gpu_dest_addr, src_buffer, size, VideoCommon::CacheType::None, true);
    accumulator.Add(gpu_dest_addr, size);
}

void MemoryManager::FlushRegion(GPUVAddr gpu_addr, size_t size,
                                VideoCommon::CacheType which) const {
    auto do_nothing = [&]([[maybe_unused]] std::size_t page_index,
                          [[maybe_unused]] std::size_t offset,
                          [[maybe_unused]] std::size_t copy_amount) {};

    auto mapped_normal = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base = (DAddr(page_table[page_index]) << cpu_page_bits) + offset;
        rasterizer->FlushRegion(dev_addr_base, copy_amount, which);
    };
    auto mapped_big = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base = (DAddr(big_page_table_dev[page_index]) << cpu_page_bits) + offset;
        rasterizer->FlushRegion(dev_addr_base, copy_amount, which);
    };
    auto flush_short_pages = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        GPUVAddr base = (page_index << big_page_bits) + offset;
        MemoryOperation(base, copy_amount, false, mapped_normal, do_nothing, do_nothing);
    };
    MemoryOperation(gpu_addr, size, true, mapped_big, do_nothing, flush_short_pages);
}

bool MemoryManager::IsMemoryDirty(GPUVAddr gpu_addr, size_t size,
                                  VideoCommon::CacheType which) const {
    bool result = false;
    auto do_nothing = [&]([[maybe_unused]] std::size_t page_index,
                          [[maybe_unused]] std::size_t offset,
                          [[maybe_unused]] std::size_t copy_amount) { return false; };

    auto mapped_normal = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base =
            (static_cast<DAddr>(page_table[page_index]) << cpu_page_bits) + offset;
        result |= rasterizer->MustFlushRegion(dev_addr_base, copy_amount, which);
        return result;
    };
    auto mapped_big = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base =
            (static_cast<DAddr>(big_page_table_dev[page_index]) << cpu_page_bits) + offset;
        result |= rasterizer->MustFlushRegion(dev_addr_base, copy_amount, which);
        return result;
    };
    auto check_short_pages = [&](std::size_t page_index, std::size_t offset,
                                 std::size_t copy_amount) {
        GPUVAddr base = (page_index << big_page_bits) + offset;
        MemoryOperation(base, copy_amount, false, mapped_normal, do_nothing, do_nothing);
        return result;
    };
    MemoryOperation(gpu_addr, size, true, mapped_big, do_nothing, check_short_pages);
    return result;
}

size_t MemoryManager::MaxContinuousRange(GPUVAddr gpu_addr, size_t size) const {
    // Repeated native SSBO/vertex binds ask for identical multi-megabyte
    // contiguous windows. A direct-mapped per-thread cache avoids rewalking
    // thousands of GPU PTEs until ANY manager maps, reserves or unmaps.
    // A result is published only if no page-table mutation raced the scan.
    struct Entry {
        const MemoryManager* owner{};
        size_t owner_id{};
        GPUVAddr address{};
        size_t length{};
        u64 revision{};
        size_t result{};
    };
    thread_local std::array<Entry, 64> cache{};
    const u64 revision = gpu_page_table_revision.load(std::memory_order_acquire);
    Entry& entry = cache[
        ((gpu_addr ^ static_cast<u64>(size)) * 0x9E3779B97F4A7C15ULL) >> 58];
    if (entry.owner == this && entry.owner_id == unique_identifier &&
        entry.address == gpu_addr && entry.length == size &&
        entry.revision == revision &&
        gpu_page_table_revision.load(std::memory_order_acquire) == revision)
        return entry.result;
    const size_t value = [&]() -> size_t {
    std::optional<DAddr> old_page_addr{};
    size_t range_so_far = 0;
    bool result{false};
    auto fail = [&]([[maybe_unused]] std::size_t page_index, [[maybe_unused]] std::size_t offset,
                    std::size_t copy_amount) {
        result = true;
        return true;
    };
    auto short_check = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base =
            (static_cast<DAddr>(page_table[page_index]) << cpu_page_bits) + offset;
        if (old_page_addr && *old_page_addr != dev_addr_base) {
            result = true;
            return true;
        }
        range_so_far += copy_amount;
        old_page_addr = {dev_addr_base + copy_amount};
        return false;
    };
    auto big_check = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base =
            (static_cast<DAddr>(big_page_table_dev[page_index]) << cpu_page_bits) + offset;
        if (old_page_addr && *old_page_addr != dev_addr_base) {
            return true;
        }
        range_so_far += copy_amount;
        old_page_addr = {dev_addr_base + copy_amount};
        return false;
    };
    auto check_short_pages = [&](std::size_t page_index, std::size_t offset,
                                 std::size_t copy_amount) {
        GPUVAddr base = (page_index << big_page_bits) + offset;
        MemoryOperation(base, copy_amount, false, short_check, fail, fail);
        return result;
    };
    MemoryOperation(gpu_addr, size, true, big_check, fail, check_short_pages);
    return range_so_far;
    }();
    if (gpu_page_table_revision.load(std::memory_order_acquire) == revision)
        entry = {this, unique_identifier, gpu_addr, size, revision, value};
    return value;
}

size_t MemoryManager::GetMemoryLayoutSize(GPUVAddr gpu_addr, size_t max_size) const {
    std::unique_lock<std::mutex> lock(guard);
    return kind_map.GetContinuousSizeFrom(gpu_addr);
}

void MemoryManager::InvalidateRegion(GPUVAddr gpu_addr, size_t size,
                                     VideoCommon::CacheType which) const {
    auto do_nothing = [&]([[maybe_unused]] std::size_t page_index,
                          [[maybe_unused]] std::size_t offset,
                          [[maybe_unused]] std::size_t copy_amount) {};

    auto mapped_normal = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base = (DAddr(page_table[page_index]) << cpu_page_bits) + offset;
        rasterizer->InvalidateRegion(dev_addr_base, copy_amount, which);
    };
    auto mapped_big = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base = (DAddr(big_page_table_dev[page_index]) << cpu_page_bits) + offset;
        rasterizer->InvalidateRegion(dev_addr_base, copy_amount, which);
    };
    auto invalidate_short_pages = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        GPUVAddr base = (page_index << big_page_bits) + offset;
        MemoryOperation(base, copy_amount, false, mapped_normal, do_nothing, do_nothing);
    };
    MemoryOperation(gpu_addr, size, true, mapped_big, do_nothing, invalidate_short_pages);
}

void MemoryManager::CopyBlock(GPUVAddr gpu_dest_addr, GPUVAddr gpu_src_addr, std::size_t size,
                              VideoCommon::CacheType which) {
    Tegra::Memory::GpuGuestMemoryScoped<u8, GuestMemoryFlags::SafeReadWrite> data(
        *this, gpu_src_addr, size);
    data.SetAddressAndSize(gpu_dest_addr, size);
    FlushRegion(gpu_dest_addr, size, which);
}

bool MemoryManager::IsGranularRange(GPUVAddr gpu_addr, std::size_t size) const {
    if (gpu_addr >= address_space_size || size == 0 || size > address_space_size - gpu_addr) {
        return false;
    }
    const auto big_entry = GetEntry(gpu_addr, true);
    if (big_entry == EntryType::Mapped) [[likely]] {
        size_t page_index = gpu_addr >> big_page_bits;
        if (IsBigPageContinuous(page_index)) [[likely]] {
            return size <= big_page_size - (gpu_addr & big_page_mask);
        }
                return size <= Core::DEVICE_PAGESIZE - (gpu_addr & Core::DEVICE_PAGEMASK);
    }
    if (big_entry == EntryType::Reserved || GetEntry(gpu_addr, false) != EntryType::Mapped) {
        return false;
    }
        return size <= Core::DEVICE_PAGESIZE - (gpu_addr & Core::DEVICE_PAGEMASK);
}

bool MemoryManager::IsContinuousRange(GPUVAddr gpu_addr, std::size_t size) const {
    // Before looking up any 4 KiB/64 KiB PTE, prove the entire interval.
    if (size == 0 || gpu_addr >= address_space_size ||
        size > address_space_size - gpu_addr)
        return false;
    std::optional<DAddr> old_page_addr{};
    bool result{true};
    auto fail = [&]([[maybe_unused]] std::size_t page_index, [[maybe_unused]] std::size_t offset,
                    std::size_t copy_amount) {
        result = false;
        return true;
    };
    auto short_check = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base =
            (static_cast<DAddr>(page_table[page_index]) << cpu_page_bits) + offset;
        if (old_page_addr && *old_page_addr != dev_addr_base) {
            result = false;
            return true;
        }
        old_page_addr = {dev_addr_base + copy_amount};
        return false;
    };
    auto big_check = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        const DAddr dev_addr_base =
            (static_cast<DAddr>(big_page_table_dev[page_index]) << cpu_page_bits) + offset;
        if (old_page_addr && *old_page_addr != dev_addr_base) {
            result = false;
            return true;
        }
        old_page_addr = {dev_addr_base + copy_amount};
        return false;
    };
    auto check_short_pages = [&](std::size_t page_index, std::size_t offset,
                                 std::size_t copy_amount) {
        GPUVAddr base = (page_index << big_page_bits) + offset;
        MemoryOperation(base, copy_amount, false, short_check, fail, fail);
        return !result;
    };
    MemoryOperation(gpu_addr, size, true, big_check, fail, check_short_pages);
    return result;
}

bool MemoryManager::IsFullyMappedRange(GPUVAddr gpu_addr, std::size_t size) const {
    // Native QMD, TIC/TSC and GPFIFO callbacks must not walk past the
    // configured GPU page table or accept the empty interval as mapped.
    if (size == 0 || gpu_addr >= address_space_size ||
        size > address_space_size - gpu_addr)
        return false;
    bool result{true};
    auto fail = [&]([[maybe_unused]] std::size_t page_index, [[maybe_unused]] std::size_t offset,
                    [[maybe_unused]] std::size_t copy_amount) {
        result = false;
        return true;
    };
    auto pass = [&]([[maybe_unused]] std::size_t page_index, [[maybe_unused]] std::size_t offset,
                    [[maybe_unused]] std::size_t copy_amount) { return false; };
    auto check_short_pages = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        GPUVAddr base = (page_index << big_page_bits) + offset;
        // A sparse reservation is not mapped backing, regardless of PTE size.
        MemoryOperation(base, copy_amount, false, pass, fail, fail);
        return !result;
    };
    MemoryOperation(gpu_addr, size, true, pass, fail, check_short_pages);
    return result;
}

boost::container::small_vector<std::pair<GPUVAddr, std::size_t>, 32>
MemoryManager::GetSubmappedRange(GPUVAddr gpu_addr, std::size_t size) const {
    boost::container::small_vector<std::pair<GPUVAddr, std::size_t>, 32> result{};
    // The read-only sparse walker has the same exact half-open VA policy
    // as GMMU map, unmap and native QMD descriptor admission.
    if (size == 0 || gpu_addr >= address_space_size ||
        size > address_space_size - gpu_addr)
        return result;
    GetSubmappedRangeImpl<true>(gpu_addr, size, result);
    return result;
}

template <bool is_gpu_address>
void MemoryManager::GetSubmappedRangeImpl(GPUVAddr gpu_addr, std::size_t size, boost::container::small_vector<std::pair<std::conditional_t<is_gpu_address, GPUVAddr, DAddr>, std::size_t>, 32>& result)
    const {
    std::optional<std::pair<std::conditional_t<is_gpu_address, GPUVAddr, DAddr>, std::size_t>> last_segment{};
    std::optional<DAddr> old_page_addr{};
    const auto split = [&last_segment, &result]([[maybe_unused]] std::size_t page_index,
                                                [[maybe_unused]] std::size_t offset,
                                                [[maybe_unused]] std::size_t copy_amount) {
        if (last_segment) {
            result.push_back(*last_segment);
            last_segment = std::nullopt;
        }
    };
    const auto extend_size_big = [this, &split, &old_page_addr,
                                  &last_segment](std::size_t page_index, std::size_t offset,
                                                 std::size_t copy_amount) {
        const DAddr dev_addr_base =
            (static_cast<DAddr>(big_page_table_dev[page_index]) << cpu_page_bits) + offset;
        if (old_page_addr) {
            if (*old_page_addr != dev_addr_base) {
                split(0, 0, 0);
            }
        }
        old_page_addr = {dev_addr_base + copy_amount};
        if (!last_segment) {
            if constexpr (is_gpu_address) {
                const GPUVAddr new_base_addr = (page_index << big_page_bits) + offset;
                last_segment = {new_base_addr, copy_amount};
            } else {
                last_segment = {dev_addr_base, copy_amount};
            }
        } else {
            last_segment->second += copy_amount;
        }
    };
    const auto extend_size_short = [this, &split, &old_page_addr,
                                    &last_segment](std::size_t page_index, std::size_t offset,
                                                   std::size_t copy_amount) {
        const DAddr dev_addr_base =
            (static_cast<DAddr>(page_table[page_index]) << cpu_page_bits) + offset;
        if (old_page_addr) {
            if (*old_page_addr != dev_addr_base) {
                split(0, 0, 0);
            }
        }
        old_page_addr = {dev_addr_base + copy_amount};
        if (!last_segment) {
            if constexpr (is_gpu_address) {
                const GPUVAddr new_base_addr = (page_index << page_bits) + offset;
                last_segment = {new_base_addr, copy_amount};
            } else {
                last_segment = {dev_addr_base, copy_amount};
            }
        } else {
            last_segment->second += copy_amount;
        }
    };
    auto do_short_pages = [&](std::size_t page_index, std::size_t offset, std::size_t copy_amount) {
        GPUVAddr base = (page_index << big_page_bits) + offset;
        MemoryOperation(base, copy_amount, false, extend_size_short, split, split);
    };
    MemoryOperation(gpu_addr, size, true, extend_size_big, split, do_short_pages);
    split(0, 0, 0);
}

void MemoryManager::FlushCaching() {
    // Flush from the invalidate accumulator
    if (accumulator.InvalidateAll([this](GPUVAddr addr, size_t size) {
        GetSubmappedRangeImpl<false>(addr, size, page_stash2);
    })) {
#ifdef PS5_NATIVE
        // A GPU-addressed CB_DATA batch may revisit the same physical pages
        // through separate GPU ranges or aliases. All writes have already
        // reached guest memory, so combine ONLY overlapping/touching device
        // intervals before the existing CPU-write ownership claim. This
        // shortens GPU-held BufferCache/TextureCache work without moving
        // page protection, skipping invalidation, or changing draw ordering.
        // Keep disjoint physical ranges separate (including sparse mappings).
        if (page_stash2.size() > 1) {
            std::sort(page_stash2.begin(), page_stash2.end(),
                      [](const auto& lhs, const auto& rhs) {
                          return lhs.first < rhs.first;
                      });
            size_t retained = 0;
            for (size_t read = 0, count = page_stash2.size(); read < count; ++read) {
                const auto [addr, size] = page_stash2[read];
                if (retained != 0 && size != 0) {
                    auto& previous = page_stash2[retained - 1];
                    // The GMMU returns valid, bounded device spans. The
                    // subtraction also avoids comparing overflow-prone ends.
                    const DAddr offset = addr - previous.first;
                    if (previous.second != 0 && offset <= previous.second) {
                        previous.second = std::max(previous.second,
                                                   static_cast<size_t>(offset) + size);
                        continue;
                    }
                }
                page_stash2[retained++] = {addr, size};
            }
            page_stash2.resize(retained);
        }
#endif
        rasterizer->InnerInvalidation(VideoCommon::FixSmallVectorADL(page_stash2));
        page_stash2.clear();
    }
}

const u8* MemoryManager::GetSpan(const GPUVAddr src_addr, const std::size_t size) const {
    if (size == 0 || src_addr >= address_space_size ||
        size > address_space_size - src_addr ||
        !IsContinuousRange(src_addr, size)) {
        return nullptr;
    }
    auto dev_addr = GpuToCpuAddress(src_addr);
    if (dev_addr) {
        return memory.GetSpan(*dev_addr, size);
    }
    return nullptr;
}

u8* MemoryManager::GetSpan(const GPUVAddr src_addr, const std::size_t size) {
    if (size == 0 || src_addr >= address_space_size ||
        size > address_space_size - src_addr ||
        !IsContinuousRange(src_addr, size)) {
        return nullptr;
    }
    auto dev_addr = GpuToCpuAddress(src_addr);
    if (dev_addr) {
        return memory.GetSpan(*dev_addr, size);
    }
    return nullptr;
}

} // namespace Tegra
