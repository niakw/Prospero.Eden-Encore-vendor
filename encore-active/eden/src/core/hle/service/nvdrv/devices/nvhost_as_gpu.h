// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2021 yuzu Emulator Project
// SPDX-FileCopyrightText: 2021 Skyline Team and Contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <bit>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include "common/container/unordered_set.h"
#include <vector>

#include "common/address_space.h"
#include "common/common_funcs.h"
#include "common/common_types.h"
#include "common/scratch_buffer.h"
#include "common/swap.h"
#include "core/hle/service/nvdrv/core/nvmap.h"
#include "core/hle/service/nvdrv/devices/native_sparse_remap.h"
#include "core/hle/service/nvdrv/devices/nvdevice.h"

namespace Kernel { class KProcess; }

namespace Tegra {
class MemoryManager;
} // namespace Tegra

namespace Service::Nvidia {
class Module;
}

namespace Service::Nvidia::NvCore {
class Container;
class NvMap;
} // namespace Service::Nvidia::NvCore

namespace Service::Nvidia::Devices {

enum class MappingFlags : u32 {
    None = 0,
    Fixed = 1 << 0,
    Sparse = 1 << 1,
    Remap = 1 << 8,
};
DECLARE_ENUM_FLAG_OPERATORS(MappingFlags);

class nvhost_as_gpu final : public nvdevice,
                            public std::enable_shared_from_this<nvhost_as_gpu> {
public:
    explicit nvhost_as_gpu(Core::System& system_, Module& module, NvCore::Container& core);
    ~nvhost_as_gpu() override;

    NvResult Ioctl1(DeviceFD fd, Ioctl command, std::span<const u8> input,
                    std::span<u8> output) override;
    NvResult Ioctl2(DeviceFD fd, Ioctl command, std::span<const u8> input,
                    std::span<const u8> inline_input, std::span<u8> output) override;
    NvResult Ioctl3(DeviceFD fd, Ioctl command, std::span<const u8> input, std::span<u8> output,
                    std::span<u8> inline_output) override;

    void OnOpen(NvCore::SessionId session_id, DeviceFD fd) override;
    void OnClose(DeviceFD fd) override;

    // Bounded NS2 research GMMU mappings. These do not enable Ampere shaders.
    NvResult MapNative4K(u32 handle_id, u64 address, u64 source, u64 size, u8 kind,
                         bool gpu_cacheable = false);
    // Reserve native 4K VA and map a real NVMap-backed image in one AS lock.
    NvResult MapNativeImage(u32 handle_id, u64 source, u64 size, u64& address);
    [[nodiscard]] bool OwnsNativeProcess(Kernel::KProcess* process);
    // GSV owns the opaque VM lifetime. Retiring it invalidates future NVDRV
    // ioctls without destroying the GMMU while a scheduler channel still
    // holds this AS through ChannelState::address_space_owner.
    // Called by GSV with its shared-state mutex held, after mapping replay
    // and before publication becomes visible to VM retirement.
    [[nodiscard]] bool CommitNativeVmImport(u32 id);
    void RetireNativeVm(u32 id);
    [[nodiscard]] bool NativeSubmissionAllowed() const;
    [[nodiscard]] std::shared_ptr<const std::atomic_bool> CaptureNativeSubmissionLease() const;
    // Transfer an existing exact 101 identity view to 211 without another pin.
    NvResult PromoteNativeIdentity4K(u32 handle_id, u64 address, u64 size, u8 kind,
                                    bool gpu_cacheable);
    NvResult UnmapNative4K(u64 address, u64 size);
    // GSV worker 102: after GPU retirement, remove all remaining raw NVDRV
    // mappings of its destroyed guest-memory handle in this process only.
    [[nodiscard]] bool HasNativeMappingsOfHandle(u32 handle_id);
    NvResult RetireNativeHandleMappingsAfterFence(u32 handle_id);
    NvResult ReserveNativeSparse4K(u64 address, u64 size, u8 page_shift = 12);
    NvResult ReleaseNativeSparse4K(u64 address, u64 size);
    NvResult RemapNativeSparse(std::span<const NativeSparseRemapEntry> entries);
    // A failed GMMU batch may have left partially updated PTEs. The GPU-only
    // 214 backing owner must not FreeHandle / unmap its CPU alias in that case.
    [[nodiscard]] bool IsNativeSparsePoisoned();
    // Lichii #1199 equivalent: snapshot every sparse GPU range that still
    // references a guest memory handle before TIPC 102 destroys that memory.
    // Read-only and transactional: allocation failure leaves GMMU/pins intact.
    NvResult SnapshotNativeSparseHandle(u32 handle_id,
                                        std::vector<NativeSparseRange>& ranges);
    NvResult ModifyNativeKind(u64 address, u64 size, u8 kind);

    Kernel::KEvent* QueryEvent(u32 event_id) override;

    struct VaRegion {
        u64 offset;
        u32 page_size;
        u32 _pad0_;
        u64 pages;
    };
    static_assert(sizeof(VaRegion) == 0x18);

private:
    void PoisonNativeAddressSpace() noexcept;

    struct IoctlAllocAsEx {
        u32_le flags{}; // usually passes 1
        s32_le as_fd{}; // ignored; passes 0
        u32_le big_page_size{};
        u32_le reserved{}; // ignored; passes 0
        u64_le va_range_start{};
        u64_le va_range_end{};
        u64_le va_range_split{};
    };
    static_assert(sizeof(IoctlAllocAsEx) == 40, "IoctlAllocAsEx is incorrect size");

    struct NativeVmImport {
        u32_le version{};
        u32_le vm_id{};
        u64_le reserved{};
        u64_le user_first{};
        u64_le user_end{};
        u64_le reserved2{};
    };
    static_assert(sizeof(NativeVmImport) == 40, "NativeVmImport is incorrect size");

    struct IoctlAllocSpace {
        u32_le pages{};
        u32_le page_size{};
        MappingFlags flags{};
        INSERT_PADDING_WORDS(1);
        union {
            u64_le offset;
            u64_le align;
        };
    };
    static_assert(sizeof(IoctlAllocSpace) == 24, "IoctlInitializeEx is incorrect size");

    struct IoctlFreeSpace {
        u64_le offset{};
        u32_le pages{};
        u32_le page_size{};
    };
    static_assert(sizeof(IoctlFreeSpace) == 16, "IoctlFreeSpace is incorrect size");

    struct IoctlRemapEntry {
        u16 flags;
        u16 kind;
        NvCore::NvMap::Handle::Id handle;
        u32 handle_offset_big_pages;
        u32 as_offset_big_pages;
        u32 big_pages;
    };
    static_assert(sizeof(IoctlRemapEntry) == 20, "IoctlRemapEntry is incorrect size");

    ::Common::unordered_set<s64_le> map_buffer_offsets{};

    struct IoctlMapBufferEx {
        MappingFlags flags{}; // bit0: fixed_offset, bit2: cacheable
        u32_le kind{};        // -1 is default
        NvCore::NvMap::Handle::Id handle;
        u32_le page_size{}; // 0 means don't care
        s64_le buffer_offset{};
        u64_le mapping_size{};
        s64_le offset{};
    };
    static_assert(sizeof(IoctlMapBufferEx) == 40, "IoctlMapBufferEx is incorrect size");

    struct IoctlUnmapBuffer {
        s64_le offset{};
    };
    static_assert(sizeof(IoctlUnmapBuffer) == 8, "IoctlUnmapBuffer is incorrect size");

    struct IoctlBindChannel {
        s32_le fd{};
    };
    static_assert(sizeof(IoctlBindChannel) == 4, "IoctlBindChannel is incorrect size");

    struct IoctlGetVaRegions {
        u64_le buf_addr{}; // (contained output user ptr on linux, ignored)
        u32_le buf_size{}; // forced to 2*sizeof(struct va_region)
        u32_le reserved{};
        std::array<VaRegion, 2> regions{};
    };
    static_assert(sizeof(IoctlGetVaRegions) == 16 + sizeof(VaRegion) * 2,
                  "IoctlGetVaRegions is incorrect size");

    NvResult AllocAsEx(IoctlAllocAsEx& params);
    NvResult ImportNativeVm(const NativeVmImport& params);
    bool ResetFailedNativeVmImport();
    void ReleaseNativeVmBinding();
    [[nodiscard]] bool EnsureNativeEpochCurrent();
    [[nodiscard]] bool NativeEpochCurrent() const;
    NvResult AllocateSpace(IoctlAllocSpace& params);
    NvResult Remap(std::span<IoctlRemapEntry> params);
    NvResult MapBufferEx(IoctlMapBufferEx& params);
    NvResult UnmapBuffer(IoctlUnmapBuffer& params);
    NvResult FreeSpace(IoctlFreeSpace& params);
    NvResult BindChannel(IoctlBindChannel& params);

    void GetVARegionsImpl(IoctlGetVaRegions& params);
    NvResult GetVARegions1(IoctlGetVaRegions& params);
    NvResult GetVARegions3(IoctlGetVaRegions& params, std::span<VaRegion> regions);

    [[nodiscard]] bool FreeMappingLocked(u64 offset) noexcept;

    Module& module;

    NvCore::Container& container;
    NvCore::NvMap& nvmap;

    struct Mapping {
        DAddr ptr;
        u64 offset;
        u64 size;
        NvCore::NvMap::Handle::Id handle;
        bool fixed : 1;
        bool big_page : 1; // Only valid if fixed == false
        bool sparse_alloc : 1;
        // Raw worker 211 GpuCacheability. The software GMMU currently has no
        // cacheability PTE field, but the exact mapping owner must retain it.
        bool gpu_cacheable : 1;

        Mapping(NvCore::NvMap::Handle::Id handle_, DAddr ptr_, u64 offset_, u64 size_,
                bool fixed_, bool big_page_, bool sparse_alloc_, bool gpu_cacheable_ = false)
            : ptr(ptr_), offset(offset_), size(size_), handle(handle_)
            , fixed(fixed_), big_page(big_page_), sparse_alloc(sparse_alloc_)
            , gpu_cacheable(gpu_cacheable_)
        {}
    };

    struct Allocation {
        std::vector<u64> mappings;
        u64 size;
        u32 page_size;
        bool sparse;
        bool big_pages;
    };

    //!< This maps the base addresses of mapped buffers to their total sizes and
    //!< mapping type, this is needed as what was originally a single buffer may
    //!< have been split into multiple GPU side buffers with the remap flag.
    // Sparse reservations have no NvMap pins until remap support is verified.
    struct NativeSparseRegion {
        u64 size{};
        u8 page_shift{12};
    };
    std::map<u64, NativeSparseRegion> native_sparse_regions;
    NativeSparseMappingTable native_sparse_mappings;
    std::map<u32, DAddr> native_sparse_pins;
    // If a GMMU page allocation fails mid-batch, preserve all physical
    // backing until the owning GPU address space is retired. Subsequent
    // sparse mutations fail closed instead of unpinning a live partial PTE.
    // Written by mapping rollback under mutex; read at channel admission.
    std::atomic_bool native_sparse_poisoned{};
    // Every admitted native CommandList retains this independent health token.
    // Poison/revocation flips it without freeing the AS, so already-queued GPU
    // work fails closed before consuming commands or publishing completion.
    std::shared_ptr<std::atomic_bool> m_native_submission_lease{
        std::make_shared<std::atomic_bool>(true)};
    std::map<u64, Mapping> mapping_map;
    //!< Holds allocations created by AllocSpace from
    //!< which fixed buffers can be mapped into
    std::map<u64, Allocation> allocation_map;
    std::mutex mutex; //!< Locks all AS operations
    Kernel::KProcess* m_native_process{};
    // Some NS2 runtimes may open the AS descriptor before GSV publishes the
    // process epoch. Zero means no epoch has been captured yet. Promotion is
    // atomic and sticky: unregister/re-register can only invalidate this FD.
    std::atomic<u64> m_native_generation{};
    u32 m_native_vm_id{};
    std::atomic_bool m_native_vm_retired{};
    // BindChannel retains the real NvCore session while any scheduler
    // ChannelState owns this AS; otherwise CloseSession can unmap backing
    // handles even though the AS shared_ptr itself is still alive.
    std::optional<NvCore::SessionId> m_nv_session{};
    bool m_channel_session_retained{};

    struct VM {
        static constexpr u32 YUZU_PAGESIZE{0x1000};
        static constexpr u32 PAGE_SIZE_BITS{static_cast<u32>(std::countr_zero<u32>(YUZU_PAGESIZE))};

        static constexpr u32 SUPPORTED_BIG_PAGE_SIZES{0x30000};
        static constexpr u32 DEFAULT_BIG_PAGE_SIZE{0x20000};
        u32 big_page_size{DEFAULT_BIG_PAGE_SIZE};
        u32 big_page_size_bits{static_cast<u32>(std::countr_zero<u32>(DEFAULT_BIG_PAGE_SIZE))};

        static constexpr u32 VA_START_SHIFT{10};
        static constexpr u64 DEFAULT_VA_SPLIT{1ULL << 34};
        static constexpr u64 DEFAULT_VA_RANGE{1ULL << 37};
        u64 va_range_start{DEFAULT_BIG_PAGE_SIZE << VA_START_SHIFT};
        u64 va_range_split{DEFAULT_VA_SPLIT};
        u64 va_range_end{DEFAULT_VA_RANGE};

        using Allocator = Common::FlatAllocator<u32, 0, 32>;

        std::optional<Allocator> big_page_allocator;
        std::optional<Allocator> small_page_allocator; //! Shared as this is also used by nvhost::GpuChannel

        bool initialised{};
    } vm;
    // Each NVDRV address-space descriptor owns its real GMMU. Separate
    // views may have equivalent VA limits but cannot alias page tables
    // without a shared, synchronised allocator and a validated ABI.
    std::unique_ptr<Tegra::MemoryManager> gmmu;

    struct IoctlNx2SyncpointShimInfo {
        u64_le address{};
        u32_le stride{};
        u32_le count{};
    };
    static_assert(sizeof(IoctlNx2SyncpointShimInfo) == 16);
    NvResult Nx2GetSyncpointShimInfo(IoctlNx2SyncpointShimInfo& params);
    bool nx2_syncpoint_shim{};
};

} // namespace Service::Nvidia::Devices
