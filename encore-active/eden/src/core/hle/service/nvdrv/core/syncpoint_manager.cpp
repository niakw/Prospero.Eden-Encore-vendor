// SPDX-FileCopyrightText: 2022 yuzu Emulator Project
// SPDX-FileCopyrightText: 2022 Skyline Team and Contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdio>

#include "common/assert.h"
#include "common/logging.h"
#include "core/hle/service/nvdrv/core/syncpoint_manager.h"
#include "video_core/host1x/host1x.h"

namespace Service::Nvidia::NvCore {

SyncpointManager::SyncpointManager(Tegra::Host1x::Host1x& host1x_) : host1x{host1x_} {
    constexpr u32 VBlank0SyncpointId{26};
    constexpr u32 VBlank1SyncpointId{27};

    // Reserve both vblank syncpoints as client managed as they use Continuous Mode
    // Refer to section 14.3.5.3 of the TRM for more information on Continuous Mode
    // https://github.com/Jetson-TX1-AndroidTV/android_kernel_jetson_tx1_hdmi_primary/blob/8f74a72394efb871cb3f886a3de2998cd7ff2990/drivers/gpu/host1x/drm/dc.c#L660
    ReserveSyncpoint(VBlank0SyncpointId, true);
    ReserveSyncpoint(VBlank1SyncpointId, true);

    // The legacy allocator keeps syncpoint 0 as its "none" sentinel, so it
    // never reserves ID 0. NS2 guests can still post a host SEM_EXECUTE
    // acquire on the shim counter 0 (aperture base + 0 * stride, seen in
    // Pokopia). Mark its shim epoch live without making ID 0 allocatable:
    // the retired value stays 0 and readers no longer fail the channel.
    host1x.GetSyncpointManager().SetNativeShimReservation(0, true);

    for (u32 syncpoint_id : channel_syncpoints) {
        if (syncpoint_id) {
            ReserveSyncpoint(syncpoint_id, false);
        }
    }
}

SyncpointManager::~SyncpointManager() {
    host1x.GetSyncpointManager().SetNativeShimReservation(0, false);
    // Queued command lists may retain the token, not this manager.
    for (u32 id = 0; id < syncpoints.size(); ++id) {
        auto& syncpoint = syncpoints[id];
        if (syncpoint.native_wait_lease)
            syncpoint.native_wait_lease->store(false, std::memory_order_release);
        if (syncpoint.reserved)
            host1x.GetSyncpointManager().SetNativeShimReservation(id, false);
    }
}

u32 SyncpointManager::ReserveSyncpoint(u32 id, bool client_managed) {
    auto& syncpoint = syncpoints.at(id);

    if (syncpoint.reserved) {
        ASSERT_MSG(false, "Requested syncpoint is in use");
        return 0;
    }

    syncpoint.reserved = true;
    syncpoint.interface_managed = client_managed;
    host1x.GetSyncpointManager().SetNativeShimReservation(id, true);
#ifdef PS5_NATIVE
    std::fprintf(stderr, "EDEN_NS2_SYNCPT_RESERVE id=%u managed=%u\n", id,
                 client_managed ? 1U : 0U);
#endif

    return id;
}

u32 SyncpointManager::FindFreeSyncpoint() {
    for (u32 i{1}; i < syncpoints.size(); i++) {
        if (!syncpoints[i].reserved &&
            !host1x.GetSyncpointManager().HasPendingGpuRetirement(i)) {
            return i;
        }
    }
    ASSERT_MSG(false, "Failed to find a free syncpoint!");
    return 0;
}

u32 SyncpointManager::AllocateSyncpoint(bool client_managed) {
    std::lock_guard lock(reservation_lock);
    const u32 id = FindFreeSyncpoint();
    return id != 0 ? ReserveSyncpoint(id, client_managed) : 0;
}

// NS2 decoder-only path: scan and reserve under the SAME mutex. Checking
// free IDs outside this lock would race other GPU/NVDEC allocations; the
// legacy allocator still asserts on exhaustion; neither path reserves ID 0.
u32 SyncpointManager::TryAllocateSyncpoint(bool client_managed) {
    std::lock_guard lock(reservation_lock);
    for (u32 id{1}; id < syncpoints.size(); ++id) {
        if (!syncpoints[id].reserved &&
            !host1x.GetSyncpointManager().HasPendingGpuRetirement(id)) {
            return ReserveSyncpoint(id, client_managed);
        }
    }
    return 0; // Explicit exhaustion; never reserve the sentinel.
}

void SyncpointManager::FreeSyncpoint(u32 id) {
    std::lock_guard lock(reservation_lock);
    auto& syncpoint = syncpoints.at(id);
    ASSERT(syncpoint.reserved);
    // Invalidate the old generation before making its ID reusable.
    if (syncpoint.native_wait_lease) {
        syncpoint.native_wait_lease->store(false, std::memory_order_release);
        syncpoint.native_wait_lease.reset();
    }
#ifdef PS5_NATIVE
    std::fprintf(stderr, "EDEN_NS2_SYNCPT_FREE id=%u\n", id);
#endif
    host1x.GetSyncpointManager().SetNativeShimReservation(id, false);
    syncpoint.reserved = false;
}

std::shared_ptr<const std::atomic<bool>> SyncpointManager::CaptureNativeSyncpointLease(u32 id) {
    if (id == 0 || id >= SyncpointCount) return {};
    const std::scoped_lock lock{reservation_lock};
    auto& syncpoint = syncpoints[id];
    if (!syncpoint.reserved) return {};
    if (!syncpoint.native_wait_lease)
        syncpoint.native_wait_lease = std::make_shared<std::atomic<bool>>(true);
    return syncpoint.native_wait_lease;
}

bool SyncpointManager::IsSyncpointAllocated(u32 id) const {
    if (id == 0 || id >= SyncpointCount) return false;
    // The native decoder queries while NVDRV may free the slot.
    std::scoped_lock lock{reservation_lock};
    return syncpoints[id].reserved;
}

bool SyncpointManager::HasSyncpointExpired(u32 id, u32 threshold) const {
    const std::scoped_lock lock{reservation_lock};
    const SyncpointInfo& syncpoint{syncpoints.at(id)};

    if (!syncpoint.reserved) {
        ASSERT(false);
        return false;
    }

    // If the interface manages counters then we don't keep track of the maximum value as it handles
    // sanity checking the values then
    if (syncpoint.interface_managed) {
        return static_cast<s32>(syncpoint.counter_min - threshold) >= 0;
    } else {
        return (syncpoint.counter_max - threshold) >= (syncpoint.counter_min - threshold);
    }
}

u32 SyncpointManager::IncrementSyncpointMaxExt(u32 id, u32 amount) {
    const std::scoped_lock lock{reservation_lock};
    auto& syncpoint = syncpoints.at(id);

    if (!syncpoint.reserved) {
        ASSERT(false);
        return 0;
    }

    return syncpoint.counter_max += amount;
}

u32 SyncpointManager::ReadSyncpointMinValue(u32 id) {
    const std::scoped_lock lock{reservation_lock};
    auto& syncpoint = syncpoints.at(id);

    if (!syncpoint.reserved) {
        ASSERT(false);
        return 0;
    }

    return syncpoint.counter_min;
}

u32 SyncpointManager::UpdateMin(u32 id) {
    const std::scoped_lock lock{reservation_lock};
    auto& syncpoint = syncpoints.at(id);

    if (!syncpoint.reserved) {
        ASSERT(false);
        return 0;
    }

    syncpoint.counter_min = host1x.GetSyncpointManager().GetHostSyncpointValue(id);
    return syncpoint.counter_min;
}

u32 SyncpointManager::CompleteSyncpoint(u32 id) {
    u32 max{};
    {
        const std::scoped_lock lock{reservation_lock};
        const auto& syncpoint = syncpoints.at(id);
        if (!syncpoint.reserved) {
            ASSERT(false);
            return 0;
        }
        max = syncpoint.counter_max.load(std::memory_order_relaxed);
    }
    // The caller stopped the NVDEC/VIC worker and retains the reservation.
    // Never hold reservation_lock across Host1x increments: they can invoke
    // callbacks that query the NVDRV syncpoint manager again.
    // A close can drop queued NVDEC/VIC lists after their fence maximum was
    // reserved. Complete only a small, plausible channel-owned deficit; a large
    // wrapped/unrelated gap is left untouched rather than fabricating progress.
    constexpr u32 MaxShortfall = 1U << 16;
    auto& host1x_syncpoints = host1x.GetSyncpointManager();
    const auto complete = [&](u32 value, auto&& increment, const char* bank) {
        const u32 shortfall = max - value;
        if (static_cast<s32>(shortfall) <= 0) {
            return;
        }
        if (shortfall > MaxShortfall) {
            LOG_WARNING(Service_NVDRV,
                        "Syncpoint {} {} value {} is {} short of its max {}: left",
                        id, bank, value, shortfall, max);
            return;
        }
        for (u32 i = 0; i < shortfall; ++i) {
            increment();
        }
    };

    // Preserve Host1x semantics: producer/guest actions first, then retirement/host.
    complete(host1x_syncpoints.GetGuestSyncpointValue(id),
             [&] { host1x_syncpoints.IncrementGuest(id); }, "guest");
    complete(host1x_syncpoints.GetHostSyncpointValue(id),
             [&] { host1x_syncpoints.IncrementHost(id); }, "host");
    return UpdateMin(id);
}

NvFence SyncpointManager::GetSyncpointFence(u32 id) {
    const std::scoped_lock lock{reservation_lock};
    auto& syncpoint = syncpoints.at(id);

    if (!syncpoint.reserved) {
        ASSERT(false);
        return NvFence{};
    }

    return {
        .id = static_cast<s32>(id),
        .value = syncpoint.counter_max,
    };
}

bool SyncpointManager::IsSyncpointRetired(u32 id, u32 threshold) const {
    // VI2 returns backing only after actual GPU retirement, not a cached
    // NVDRV minimum or the earlier producer-visible increment.
    const std::scoped_lock lock{reservation_lock};
    if (id == 0 || id >= syncpoints.size() || !syncpoints[id].reserved) {
        return false;
    }
    const u32 retired = host1x.GetSyncpointManager().GetHostSyncpointValue(id);
    // Native low-word fence ordering uses a modular half-range comparison.
    return ((retired - threshold) & 0x80000000U) == 0;
}

} // namespace Service::Nvidia::NvCore
