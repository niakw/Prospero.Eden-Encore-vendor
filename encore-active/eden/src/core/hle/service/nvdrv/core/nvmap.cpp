// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2022 yuzu Emulator Project
// SPDX-FileCopyrightText: 2022 Skyline Team and Contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <functional>
#include <limits>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/logging.h"
#include "core/core.h"
#include "core/hle/service/nvdrv/core/container.h"
#include "core/hle/service/nvdrv/core/heap_mapper.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/service/nvdrv/core/nvmap.h"
#include "core/memory.h"
#include "video_core/host1x/host1x.h"

using Core::Memory::YUZU_PAGESIZE;
constexpr size_t BIG_PAGE_SIZE = YUZU_PAGESIZE * 16;

namespace Service::Nvidia::NvCore {
NvMap::Handle::Handle(Kernel::KernelCore& kernel, u64 size_, Id id_)
    : size(size_), aligned_size(size), orig_size(size), id(id_), device_share_owner{kernel} {
    flags.raw = 0;
}

NvMap::Handle::~Handle() {
    // Unlock the original guest page table only when the very last shared
    // owner is gone, including transient GetHandle lookups after guest free.
    // The scoped process reference outlives this call and then closes itself.
    if (device_share_owner.IsNotNull()) {
        const auto result =
            device_share_owner->GetPageTable().UnlockForDeviceAddressSpace(address, size);
        if (result.IsError()) {
            LOG_ERROR(Service_NVDRV, "NVMap final device-share unlock failed: {:#x}", result.raw);
        }
    }
}

NvResult NvMap::Handle::Alloc(Flags pFlags, u32 pAlign, u8 pKind, u64 pAddress,
                              NvCore::SessionId pSessionId) {
    std::scoped_lock lock(mutex);
    // Handles cannot be allocated twice
    if (allocated) {
        return NvResult::AccessDenied;
    }

    flags = pFlags;
    kind = pKind;
    align = pAlign < YUZU_PAGESIZE ? YUZU_PAGESIZE : pAlign;
    session_id = pSessionId;

    // This flag is only applicable for handles with an address passed
    if (pAddress) {
        flags.keep_uncached_after_free.Assign(0);
    } else {
        LOG_CRITICAL(Service_NVDRV,
                     "Mapping nvmap handles without a CPU side address is unimplemented!");
    }

    size = Common::AlignUp(size, YUZU_PAGESIZE);
    aligned_size = Common::AlignUp(size, align);
    address = pAddress;
    allocated = true;

    return NvResult::Success;
}

NvResult NvMap::Handle::Duplicate(bool internal_session) {
    std::scoped_lock lock(mutex);
    // Unallocated handles cannot be duplicated as duplication requires memory accounting (in HOS).
    // A thread which retained a stale shared_ptr before exclusive retirement
    // cannot resurrect the native handle after waiting for this mutex.
    // The final FreeHandle may already have erased this object from the
    // global handle table while another owner retained a stale shared_ptr.
    // Never resurrect an allocation with no live guest, internal or pin owner.
    if (!allocated || native_retired ||
        (dupes <= 0 && internal_dupes <= 0 && pins <= 0)) [[unlikely]] {
        return NvResult::BadValue;
    }

    // If we internally use FromId the duplication tracking of handles won't work accurately due to
    // us not implementing per-process handle refs.
    if (internal_session) {
        internal_dupes++;
    } else {
        dupes++;
    }

    return NvResult::Success;
}

NvMap::NvMap(Container& core_, Tegra::Host1x::Host1x& host1x_) : host1x{host1x_}, core{core_} {}

void NvMap::AddHandle(std::shared_ptr<Handle> handle_description) {
    std::scoped_lock lock(handles_lock);

    handles.emplace(handle_description->id, std::move(handle_description));
}

void NvMap::UnmapHandle(Handle& handle_description) {
    // Remove pending unmap queue entry if needed
    if (handle_description.unmap_queue_entry) {
        unmap_queue.erase(*handle_description.unmap_queue_entry);
        handle_description.unmap_queue_entry.reset();
    }

    // Free and unmap the handle from Host1x GMMU
    if (handle_description.pin_virt_address) {
        host1x.gmmu_manager.Unmap(static_cast<GPUVAddr>(handle_description.pin_virt_address),
                            handle_description.size);
        host1x.Allocator().Free(handle_description.pin_virt_address,
                                static_cast<u32>(handle_description.aligned_size));
        handle_description.pin_virt_address = 0;
    }

    // Free and unmap the handle from the SMMU
    const size_t map_size = handle_description.size;
    if (!handle_description.in_heap) {
        auto& smmu = host1x.MemoryManager();
        size_t aligned_up = Common::AlignUp(handle_description.aligned_size, BIG_PAGE_SIZE);
        smmu.Unmap(handle_description.d_address, map_size);
        smmu.Free(handle_description.d_address, static_cast<size_t>(aligned_up));
        handle_description.d_address = 0;
        return;
    }
    const VAddr vaddress = handle_description.address;
    auto* session = core.GetSession(handle_description.session_id);
    if (!session || !session->mapper) {
        LOG_ERROR(Service_NVDRV, "Reject unmap with missing NVMap session/heap mapper");
        return;
    }
    session->mapper->Unmap(vaddress, map_size);
    handle_description.d_address = 0;
    handle_description.in_heap = false;
}

bool NvMap::TryRemoveHandle(const Handle& handle_description) {
    // No dupes left, we can remove from handle map
    if (handle_description.dupes == 0 && handle_description.internal_dupes == 0 &&
        handle_description.pins == 0 && handle_description.d_address == 0) {
        std::scoped_lock lock(handles_lock);

        auto it{handles.find(handle_description.id)};
        if (it != handles.end()) {
            handles.erase(it);
        }

        return true;
    } else {
        return false;
    }
}

NvResult NvMap::CreateHandle(u64 size, std::shared_ptr<NvMap::Handle>& result_out) {
    if (!size) [[unlikely]] {
        return NvResult::BadValue;
    }

    u32 id{next_handle_id.fetch_add(HandleIdIncrement, std::memory_order_relaxed)};
    auto handle_description{std::make_shared<Handle>(host1x.System().Kernel(), size, id)};
    AddHandle(handle_description);

    result_out = handle_description;
    return NvResult::Success;
}

std::shared_ptr<NvMap::Handle> NvMap::GetHandle(Handle::Id handle) {
    std::scoped_lock lock(handles_lock);
    try {
        return handles.at(handle);
    } catch (std::out_of_range&) {
        return nullptr;
    }
}

DAddr NvMap::GetHandleAddress(Handle::Id handle) {
    std::scoped_lock lock(handles_lock);
    try {
        return handles.at(handle)->d_address;
    } catch (std::out_of_range&) {
        return 0;
    }
}

DAddr NvMap::PinHandle(NvMap::Handle::Id handle, bool low_area_pin) {
    auto handle_description{GetHandle(handle)};
    if (!handle_description) [[unlikely]] {
        return 0;
    }

    std::scoped_lock lock(handle_description->mutex);
    if (handle_description->native_retired) return 0;
    if (!handle_description->allocated || !handle_description->address) return 0;
    const auto map_low_area = [&]() -> bool {
        if (handle_description->pin_virt_address == 0) {
            if (handle_description->aligned_size > std::numeric_limits<u32>::max())
                return false;
            const u32 address = host1x.Allocator().Allocate(u32(handle_description->aligned_size));
            if (!address) return false;
            host1x.gmmu_manager.Map(GPUVAddr(address), handle_description->d_address,
                                    handle_description->size);
            handle_description->pin_virt_address = address;
        }
        return true;
    };
    if (!handle_description->pins) {
        // If we're in the unmap queue we can just remove ourselves and return since we're already
        // mapped
        {
            // Lock now to prevent our queue entry from being removed for allocation in-between the
            // following check and erase
            std::scoped_lock queueLock(unmap_queue_lock);
            if (handle_description->unmap_queue_entry) {
                unmap_queue.erase(*handle_description->unmap_queue_entry);
                handle_description->unmap_queue_entry.reset();

                if (!handle_description->d_address) return 0;
                if (low_area_pin && !map_low_area()) {
                    // The SMMU span is still valid: preserve reclaimability.
                    unmap_queue.push_back(handle_description);
                    handle_description->unmap_queue_entry = std::prev(unmap_queue.end());
                    return 0;
                }
                handle_description->pins++;
                return low_area_pin ? static_cast<DAddr>(handle_description->pin_virt_address)
                                    : handle_description->d_address;
            }
        }

        using namespace std::placeholders;
        // If not then allocate some space and map it
        DAddr address{};
        auto& smmu = host1x.MemoryManager();
        auto* session = core.GetSession(handle_description->session_id);
        if (!session || !session->process) {
            LOG_ERROR(Service_NVDRV, "Reject pin with invalid NVMap session");
            return 0;
        }
        const VAddr vaddress = handle_description->address;
        // Alignment reserves device VA; it does not extend the CPU allocation.
        // Padded handles need a private VA reservation so their unmapped tail
        // cannot alias a neighboring handle through the shared heap mapper.
        const size_t map_size = handle_description->size;
        if (map_size == handle_description->aligned_size && session->has_preallocated_area &&
            session->mapper->IsInBounds(vaddress, map_size)) {
            handle_description->d_address = session->mapper->Map(vaddress, map_size);
            handle_description->in_heap = true;
        } else {
            size_t aligned_up = Common::AlignUp(handle_description->aligned_size, BIG_PAGE_SIZE);
            // A queued handle may be locked by another thread that is about
            // to acquire unmap_queue_lock. Never block on that handle while
            // holding the queue mutex: it would invert the lock order.
            std::size_t busy_candidates{};
            while ((address = smmu.Allocate(aligned_up)) == 0) {
                // Reclaim only real, unpinned entries. A depleted/stale queue
                // must fail explicitly instead of looping forever or calling
                // list::front() on an empty list. Do not test the NEW handle's
                // d_address: it has not been mapped yet.
                std::scoped_lock queueLock(unmap_queue_lock);
                if (unmap_queue.empty() || busy_candidates >= unmap_queue.size()) {
                    LOG_ERROR(Service_NVDRV, "No available NVMap mappings for SMMU allocation");
                    return 0;
                }
                auto freeHandleDesc = unmap_queue.front();
                if (!freeHandleDesc || freeHandleDesc.get() == handle_description.get()) {
                    if (freeHandleDesc) freeHandleDesc->unmap_queue_entry.reset();
                    unmap_queue.pop_front();
                    continue;
                }
                std::unique_lock freeLock(freeHandleDesc->mutex, std::try_to_lock);
                if (!freeLock.owns_lock()) {
                    // Rotate without invalidating the stored list iterator.
                    unmap_queue.splice(unmap_queue.end(), unmap_queue,
                                       unmap_queue.begin());
                    ++busy_candidates;
                    continue;
                }
                busy_candidates = 0;
                if (!freeHandleDesc->d_address) {
                    freeHandleDesc->unmap_queue_entry.reset();
                    unmap_queue.pop_front();
                    continue;
                }
                UnmapHandle(*freeHandleDesc);
            }

            handle_description->d_address = address;
            smmu.Map(address, vaddress, map_size, session->asid, true);
            handle_description->in_heap = false;
        }
    }

    if (!handle_description->d_address) return 0;
    if (low_area_pin && !map_low_area()) {
        // The primary SMMU mapping remains allocated; keep it available
        // for the normal finite reclaim path instead of leaking residency.
        if (!handle_description->pins) {
            std::scoped_lock queueLock(unmap_queue_lock);
            unmap_queue.push_back(handle_description);
            handle_description->unmap_queue_entry = std::prev(unmap_queue.end());
        }
        return 0;
    }
    handle_description->pins++;
    return low_area_pin ? static_cast<DAddr>(handle_description->pin_virt_address)
                        : handle_description->d_address;
}

std::optional<std::size_t> NvMap::RetainHandleSession(Handle::Id handle) {
    const auto session = core.RetainSessionForHandle(handle);
    if (!session) return std::nullopt;
    return session->id;
}

void NvMap::ReleaseHandleSession(std::size_t session_id) {
    core.CloseSession(NvCore::SessionId{session_id});
}

void NvMap::UnpinHandle(Handle::Id handle) {
    auto handle_description{GetHandle(handle)};
    if (!handle_description) {
        return;
    }

    std::scoped_lock lock(handle_description->mutex);
    if (handle_description->pins <= 0) {
        LOG_WARNING(Service_NVDRV, "Pin count imbalance detected!");
        return; // Do not make a later valid pin look unreferenced.
    }
    --handle_description->pins;
    if (!handle_description->pins) {
        {
            std::scoped_lock queueLock(unmap_queue_lock);
            if (handle_description->dupes == 0 &&
                handle_description->internal_dupes == 0) {
                // A native AS-GPU/decoder mapping may own only a pin.
                // Its guest FD can vanish before the GMMU unmaps it.
                // Release the SMMU mapping only NOW, after the last unpin.
                if (handle_description->d_address)
                    UnmapHandle(*handle_description);
            } else if (!handle_description->unmap_queue_entry) {
                unmap_queue.push_back(handle_description);
                handle_description->unmap_queue_entry = std::prev(unmap_queue.end());
            }
        }
        // Keep a failed/unavailable SMMU unmap accessible rather than
        // dropping the last owner of a still-mapped guest GPU range.
        if (handle_description->dupes == 0 &&
            handle_description->internal_dupes == 0)
            (void)TryRemoveHandle(*handle_description);
    }
}

void NvMap::DuplicateHandle(Handle::Id handle, bool internal_session) {
    auto handle_description{GetHandle(handle)};
    if (!handle_description) {
        LOG_CRITICAL(Service_NVDRV, "Unregistered handle!");
        return;
    }

    auto result = handle_description->Duplicate(internal_session);
    if (result != NvResult::Success) {
        LOG_CRITICAL(Service_NVDRV, "Could not duplicate handle!");
    }
}

std::optional<NvMap::FreeInfo> NvMap::FreeHandle(Handle::Id handle, bool internal_session) {
    return FreeHandleImpl(handle, internal_session, false);
}

std::optional<NvMap::FreeInfo> NvMap::FreeHandleIfUnpinned(Handle::Id handle) {
    return FreeHandleImpl(handle, false, true);
}

std::optional<NvMap::FreeInfo> NvMap::FreeHandleImpl(Handle::Id handle, bool internal_session,
                                                    bool exclusive_native) {
    std::weak_ptr<Handle> hWeak{GetHandle(handle)};
    FreeInfo freeInfo;

    // We use a weak ptr here so we can tell when the handle has been freed and report that back to
    // guest
    if (auto handle_description = hWeak.lock()) {
        std::scoped_lock lock(handle_description->mutex);

        if (handle_description->native_retired)
            return std::nullopt;
        if (exclusive_native) {
            // The check and the final decrement share the exact same mutex
            // as PinHandle/Duplicate. No check-then-free window is possible.
            if (internal_session || handle_description->dupes != 1 ||
                handle_description->internal_dupes != 0 || handle_description->pins != 0)
                return std::nullopt;
            handle_description->native_retired = true;
        }

        if (internal_session) {
            if (handle_description->internal_dupes <= 0) {
                LOG_WARNING(Service_NVDRV, "Internal duplicate count imbalance detected!");
                return std::nullopt;
            }
            --handle_description->internal_dupes;
        } else {
            if (handle_description->dupes <= 0) {
                LOG_WARNING(Service_NVDRV, "User duplicate count imbalance detected!");
                return std::nullopt;
            }
            --handle_description->dupes;
        }

        // A GraphicBuffer retains a real internal duplicate AND a pin
        // until the compositor retires it. Releasing the last guest ref
        // must not unmap its SMMU address or erase that still-live pin.
        // Final retirement can also arrive from the internal owner, after
        // the guest dropped all external refs. Handle both orders here.
        if (handle_description->dupes == 0 &&
            handle_description->internal_dupes == 0 &&
            handle_description->pins == 0) {
            if (handle_description->d_address) {
                std::scoped_lock queueLock(unmap_queue_lock);
                UnmapHandle(*handle_description);
            }
            handle_description->pins = 0;
        }

        // Try to remove the shared ptr to the handle from the map, if nothing else is using the
        // handle then it will now be freed when `handle_description` goes out of scope
        if (TryRemoveHandle(*handle_description)) {
            LOG_DEBUG(Service_NVDRV, "Removed nvmap handle: {}", handle);
        } else {
            LOG_DEBUG(Service_NVDRV,
                      "Tried to free nvmap handle: {} but didn't as it still has duplicates",
                      handle);
        }

        freeInfo = {
            .address = handle_description->address,
            .size = handle_description->size,
            .was_uncached = handle_description->flags.map_uncached.Value() != 0,
            .was_device_locked = handle_description->device_locked,
            // Only an allocated handle was ever locked into the device address space
            // (IocAlloc now fails instead of falling through), so only it is unlocked.
            .can_unlock = handle_description->allocated,
        };
    } else {
        return std::nullopt;
    }

    // If the handle hasn't been freed from memory, mark that
    if (!hWeak.expired()) {
        LOG_DEBUG(Service_NVDRV, "nvmap handle: {} wasn't freed as it is still in use", handle);
        freeInfo.can_unlock = false;
    }

    return freeInfo;
}

std::vector<std::shared_ptr<NvMap::Handle>> NvMap::UnmapAllHandles(
    NvCore::SessionId session_id) {
    auto handles_copy = [&] {
        std::scoped_lock lk{handles_lock};
        return handles;
    }();

    std::vector<std::shared_ptr<Handle>> released;
    for (auto& [id, handle] : handles_copy) {
        s32 guest_references{};
        {
            std::scoped_lock lk{handle->mutex};
            if (handle->session_id.id != session_id.id || handle->native_retired) {
                continue;
            }
            // FromId adds guest references to this same NvMap handle. The
            // final session close must drain all of them before the SMMU
            // ASID and heap mapper are destroyed, not just one per handle.
            guest_references = handle->dupes;
        }
        // Snapshot the count while locked: a corrupt or newly retired handle
        // must never turn session teardown into an unbounded retry loop.
        for (s32 ref = 0; ref < guest_references; ++ref) {
            if (!FreeHandle(id, false)) {
                break;
            }
        }
        // The snapshot retains shared_ptrs during cleanup. Return them so the
        // caller destroys the last owners after unlocking the session: Handle
        // destruction can close its device_share_owner process and re-enter
        // other services.
        released.push_back(std::move(handle));
    }
    return released;
}

} // namespace Service::Nvidia::NvCore
