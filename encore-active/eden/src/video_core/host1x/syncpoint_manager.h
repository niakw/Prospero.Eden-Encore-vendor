// SPDX-FileCopyrightText: 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <list>
#include <mutex>
#include <memory>
#include <utility>
#include <optional>
#include <stop_token>
#include <thread>
#include "common/common_types.h"
#include "common/intrusive_list.h"
#include "common/logging.h"

namespace Tegra::Host1x {
class SyncpointManager {
public:
    static constexpr size_t NUM_MAX_SYNCPOINTS = 192;
    // VI2 uses class-0x11 display release counters, separate from the
    // legacy Host1x/NVDRV allocation pool (0..191).
    static constexpr u32 NativeDisplayReleaseBegin = 0xc0;
    static constexpr u32 NativeSyncpointCount = 0x120;
    static constexpr u32 NativeDisplayReleaseCount = NativeSyncpointCount - NativeDisplayReleaseBegin;
    static_assert(NUM_MAX_SYNCPOINTS == NativeDisplayReleaseBegin);
    static constexpr bool IsNativeDisplayReleaseId(u32 id) {
        return id >= NativeDisplayReleaseBegin && id < NativeSyncpointCount;
    }
    // Keep an ID unavailable to NVDRV until every already-published GPU
    // retirement callback for it has finished or been destroyed. This
    // counter state can outlive Host1x during exceptional renderer teardown.
    class GpuRetirementLease {
        using Counts = std::array<std::atomic<u32>, NUM_MAX_SYNCPOINTS>;
        friend class SyncpointManager;
        std::shared_ptr<Counts> counts;
        u32 id{};
        GpuRetirementLease(std::shared_ptr<Counts> state, u32 value)
            : counts{std::move(state)}, id{value} {
            counts->at(id).fetch_add(1, std::memory_order_acq_rel);
        }
    public:
        GpuRetirementLease() = default;
        GpuRetirementLease(const GpuRetirementLease& other)
            : counts{other.counts}, id{other.id} {
            if (counts) counts->at(id).fetch_add(1, std::memory_order_acq_rel);
        }
        GpuRetirementLease(GpuRetirementLease&&) noexcept = default;
        ~GpuRetirementLease() {
            if (counts) counts->at(id).fetch_sub(1, std::memory_order_acq_rel);
        }
    };
    [[nodiscard]] GpuRetirementLease CaptureGpuRetirement(u32 id) const {
        if (id >= NUM_MAX_SYNCPOINTS) return {};
        return GpuRetirementLease{gpu_retirement_counts, id};
    }
    [[nodiscard]] bool HasPendingGpuRetirement(u32 id) const {
        return id < NUM_MAX_SYNCPOINTS &&
               gpu_retirement_counts->at(id).load(std::memory_order_acquire) != 0;
    }
    u32 GetGuestSyncpointValue(u32 id) const {
        return id < NUM_MAX_SYNCPOINTS ? syncpoints_guest[id].load(std::memory_order_acquire) : 0;
    }
    // Native NS2 observes the complete producer count; legacy NVDRV
    // keeps its original low-word interface and ordering.
    u64 GetNativeGuestSyncpointValue(u32 id) const {
        return id < NativeSyncpointCount ? native_guest_counts[id].load(std::memory_order_acquire) : ~u64{0};
    }
    // The virtual NS2 GPU shim exposes the original producer words plus
    // the low word of the display-owned, full-width retirement timeline.
    u32 GetNativeShimSyncpointValue(u32 id) const {
        return IsNativeDisplayReleaseId(id)
            ? static_cast<u32>(GetNativeGuestSyncpointValue(id))
            : GetGuestSyncpointValue(id);
    }
    // Reservation epochs authenticate virtual semaphore reads, independently
    // of the RAM-backed semaphore registry. Owners serialize reserve/free.
    // Odd epochs are live; even epochs are unreserved. Counters never reset.
    void SetNativeShimReservation(u32 id, bool live) noexcept {
        if (id >= NativeSyncpointCount) return;
        auto& epoch = native_shim_epochs[id];
        const u64 old = epoch.load(std::memory_order_relaxed);
        if (bool(old & 1U) != live)
            epoch.store(old + 1, std::memory_order_release);
    }
    u64 GetNativeShimEpoch(u32 id) const noexcept {
        return id < NativeSyncpointCount
            ? native_shim_epochs[id].load(std::memory_order_acquire) : 0;
    }
    // A native GPU wait cannot consume the earlier producer-visible increment.
    u32 GetNativeRetiredShimValue(u32 id) const {
        return IsNativeDisplayReleaseId(id)
            ? static_cast<u32>(GetNativeGuestSyncpointValue(id))
            : GetHostSyncpointValue(id);
    }
    std::optional<u32> TryAllocateNativeDisplayRelease();
    // Only the serialized VI2 owner calls these after its real release.
    // An abandoned counter with outstanding work is never recycled.
    void FreeNativeDisplayRelease(u32 id);
    void IncrementNativeDisplayRelease(u32 id);
    static constexpr bool IsNativeGuestActionReady(u64 current, u64 target, bool wide) {
        return wide ? current >= target
                    : ((static_cast<u32>(current) - static_cast<u32>(target)) & 0x80000000U) == 0;
    }
    u32 GetHostSyncpointValue(u32 id) const {
        return id < NUM_MAX_SYNCPOINTS ? syncpoints_host[id].load(std::memory_order_acquire) : 0;
    }
    struct RegisteredAction {
        explicit RegisteredAction(u32 expected_value_, u64 id_, std::function<void()>&& action_)
            : expected_value{expected_value_}, id{id_}, action{std::move(action_)} {}
        u32 expected_value;
        u64 id;
        std::function<void()> action;
        u64 native_target{};
        bool native_wide{};
    };
    using ActionHandle = u64;
    template <typename Func>
    ActionHandle RegisterGuestAction(u32 syncpoint_id, u32 expected_value, Func&& action) {
        if (syncpoint_id >= NUM_MAX_SYNCPOINTS) {
            // An id outside the table can never be reached: run the action at once, as when the
            // value was already met, so a caller waiting on it is not left hanging.
            LOG_ERROR(HW_GPU, "Ignoring guest action on invalid syncpoint {:#x}", syncpoint_id);
            action();
            return {};
        }
        return RegisterAction(syncpoints_guest[syncpoint_id], guest_action_storage[syncpoint_id],
                              expected_value, std::move(action));
    }
    template <typename Func>
    ActionHandle RegisterHostAction(u32 syncpoint_id, u32 expected_value, Func&& action) {
        if (syncpoint_id >= NUM_MAX_SYNCPOINTS) {
            LOG_ERROR(HW_GPU, "Ignoring host action on invalid syncpoint {:#x}", syncpoint_id);
            action();
            return {};
        }
        return RegisterAction(syncpoints_host[syncpoint_id], host_action_storage[syncpoint_id],
                              expected_value, std::move(action));
    }
    // NS2 GSV mode-0 waits use the low 32-bit producer counter with signed
    // modular comparison, matching nvgpu/libounce fence semantics. Keep this
    // separate from legacy Host1x absolute waits and from retired 64-bit waits.
    static constexpr bool IsWrappingGuestActionReady(u32 current, u32 target) {
        return ((current - target) & 0x80000000U) == 0;
    }
    ActionHandle RegisterWrappingGuestAction(u32 syncpoint_id, u32 target,
                                             std::function<void()>&& action);
    void DeregisterWrappingGuestAction(u32 syncpoint_id, const ActionHandle& handle);
    ActionHandle RegisterNativeGuestAction(u32 syncpoint_id, u64 target, bool wide,
                                           std::function<void()>&& action);
    void DeregisterNativeGuestAction(u32 syncpoint_id, const ActionHandle& handle);
    void DeregisterGuestAction(u32 syncpoint_id, const ActionHandle& handle);
    void DeregisterHostAction(u32 syncpoint_id, const ActionHandle& handle);
    void IncrementGuest(u32 syncpoint_id);
    // Publish the guest counter before relinquishing an external submission
    // lease. The hook must only release that lease and notify its waiters;
    // it runs under the syncpoint guard, before any guest action callback.
    void IncrementGuest(u32 syncpoint_id, const std::function<void()>& on_published);
    using GuestMirror = std::function<void(u32 syncpoint_id, u64 value)>;
    void SetGuestMirror(GuestMirror mirror);
    template <typename Func>
    void WithGuestValuesStable(Func&& func) {
        std::scoped_lock lk(guard);
        func();
    }
    void IncrementHost(u32 syncpoint_id);
    void WaitGuest(u32 syncpoint_id, u32 expected_value);
    void WaitHost(u32 syncpoint_id, u32 expected_value);
    // For CDMA workers only: a device being closed must not remain
    // indefinitely blocked behind a guest fence that can no longer fire.
    // The original two-argument API retains its normal waiting behavior.
    void WaitHost(u32 syncpoint_id, u32 expected_value, std::stop_token stop);
    bool IsReadyGuest(u32 syncpoint_id, u32 expected_value) const {
        if (syncpoint_id >= NUM_MAX_SYNCPOINTS) {
            // Matches the callers that guard with `id < NUM_MAX_SYNCPOINTS` and proceed.
            return true;
        }
        return syncpoints_guest[syncpoint_id].load(std::memory_order_acquire) >= expected_value;
    }
    bool IsReadyHost(u32 syncpoint_id, u32 expected_value) const {
        if (syncpoint_id >= NUM_MAX_SYNCPOINTS) {
            return true;
        }
        return syncpoints_host[syncpoint_id].load(std::memory_order_acquire) >= expected_value;
    }
private:
    void Increment(std::atomic<u32>& syncpoint, std::condition_variable& wait_cv,
                   std::list<RegisteredAction>& action_storage,
                   std::optional<u32> mirrored_id = std::nullopt,
                   std::list<RegisteredAction>* wrapping_storage = nullptr,
                   const std::function<void()>& on_published = {});
    ActionHandle RegisterAction(std::atomic<u32>& syncpoint,
                                std::list<RegisteredAction>& action_storage, u32 expected_value,
                                std::function<void()>&& action);
    void DeregisterAction(std::list<RegisteredAction>& action_storage, const ActionHandle& handle);
    void Wait(std::atomic<u32>& syncpoint, std::condition_variable& wait_cv, u32 expected_value);
    // Prepare and register due batches without allocating after publishing
    // the syncpoint. If batch construction itself fails, no progress leaks.
    struct DueActions : Common::IntrusiveListBaseNode<DueActions> {
        std::list<RegisteredAction> pending;
        ActionHandle running{};
        std::thread::id thread{std::this_thread::get_id()};
    };
    std::shared_ptr<std::array<std::atomic<u32>, NUM_MAX_SYNCPOINTS>> gpu_retirement_counts =
        std::make_shared<std::array<std::atomic<u32>, NUM_MAX_SYNCPOINTS>>();
    std::array<std::atomic<u32>, NUM_MAX_SYNCPOINTS> syncpoints_guest{};
    std::array<std::atomic<u32>, NUM_MAX_SYNCPOINTS> syncpoints_host{};
    std::array<std::atomic<u64>, NativeSyncpointCount> native_guest_counts{};
    std::array<std::atomic<u64>, NativeSyncpointCount> native_shim_epochs{};
    std::array<std::list<RegisteredAction>, NativeSyncpointCount> native_guest_actions;
    std::array<bool, NativeDisplayReleaseCount> display_release_used{};
    std::array<std::atomic<u32>, NativeDisplayReleaseCount> display_release_low{};
    // No legacy actions are registered on this separate class of counter.
    std::list<RegisteredAction> display_release_unused_legacy_actions;
    std::array<std::list<RegisteredAction>, NUM_MAX_SYNCPOINTS> wrapping_guest_actions;
    std::array<std::list<RegisteredAction>, NUM_MAX_SYNCPOINTS> guest_action_storage;
    std::array<std::list<RegisteredAction>, NUM_MAX_SYNCPOINTS> host_action_storage;
    std::mutex guard;
    u64 last_action_id{};
    GuestMirror guest_mirror;
    Common::IntrusiveListBaseTraits<DueActions>::ListType due_actions;
    std::condition_variable wait_guest_cv;
    std::condition_variable wait_host_cv;
    std::condition_variable action_done_cv;
};
} // namespace Tegra::Host1x
