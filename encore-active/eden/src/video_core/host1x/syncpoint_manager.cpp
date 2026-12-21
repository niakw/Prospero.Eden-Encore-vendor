// SPDX-FileCopyrightText: Copyright 2025 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <cstdio>
#include "common/logging.h"
#include "common/scope_exit.h"
#include "video_core/host1x/syncpoint_manager.h"

namespace Tegra::Host1x {
SyncpointManager::ActionHandle SyncpointManager::RegisterAction(
    std::atomic<u32>& syncpoint, std::list<RegisteredAction>& action_storage, u32 expected_value,
    std::function<void()>&& action) {
    if (syncpoint.load(std::memory_order_acquire) >= expected_value) {
        action();
        return {};
    }
    {
        std::scoped_lock lk(guard);
        if (syncpoint.load(std::memory_order_relaxed) < expected_value) {
            auto it = action_storage.begin();
            while (it != action_storage.end() && it->expected_value < expected_value) ++it;
            do { ++last_action_id; } while (last_action_id == 0);
            return action_storage.emplace(it, expected_value, last_action_id, std::move(action))->id;
        }
    }
    action();
    return {};
}

void SyncpointManager::DeregisterAction(std::list<RegisteredAction>& action_storage,
                                        const ActionHandle& handle) {
    if (handle == 0) return;
    const auto matches = [&handle](const RegisteredAction& action) { return action.id == handle; };
    std::unique_lock lk(guard);
    if (const auto it = std::ranges::find_if(action_storage, matches); it != action_storage.end()) {
        action_storage.erase(it);
        return;
    }
    while (true) {
        const DueActions* running_in{};
        for (DueActions& due : due_actions) {
            if (const auto it = std::ranges::find_if(due.pending, matches);
                it != due.pending.end()) {
                due.pending.erase(it);
                return;
            }
            if (due.running == handle) running_in = &due;
        }
        if (running_in == nullptr || running_in->thread == std::this_thread::get_id()) return;
        action_done_cv.wait(lk);
    }
}

SyncpointManager::ActionHandle SyncpointManager::RegisterWrappingGuestAction(
    u32 id, u32 target, std::function<void()>&& action) {
    if (id >= NUM_MAX_SYNCPOINTS) {
        LOG_ERROR(HW_GPU, "Ignoring wrapping guest action on invalid syncpoint {:#x}", id);
        action();
        return {};
    }
    {
        std::scoped_lock lk(guard);
        const u32 current = syncpoints_guest[id].load(std::memory_order_relaxed);
        if (!IsWrappingGuestActionReady(current, target)) {
            do { ++last_action_id; } while (last_action_id == 0);
            return wrapping_guest_actions[id]
                .emplace_back(target, last_action_id, std::move(action)).id;
        }
    }
    action();
    return {};
}

void SyncpointManager::DeregisterWrappingGuestAction(
    u32 id, const ActionHandle& handle) {
    if (id < NUM_MAX_SYNCPOINTS)
        DeregisterAction(wrapping_guest_actions[id], handle);
}

SyncpointManager::ActionHandle SyncpointManager::RegisterNativeGuestAction(
    u32 id, u64 target, bool wide, std::function<void()>&& action) {
    if (id >= NativeSyncpointCount) {
        LOG_ERROR(HW_GPU, "Ignoring native guest action on invalid syncpoint {:#x}", id);
        action();
        return {};
    }
    {
        std::scoped_lock lk(guard);
        if (!IsNativeGuestActionReady(native_guest_counts[id].load(std::memory_order_relaxed),
                                      target, wide)) {
            do { ++last_action_id; } while (last_action_id == 0);
            auto& entry = native_guest_actions[id].emplace_back(0, last_action_id, std::move(action));
            entry.native_target = target;
            entry.native_wide = wide;
            return entry.id;
        }
    }
    action();
    return {};
}

void SyncpointManager::DeregisterNativeGuestAction(u32 id, const ActionHandle& handle) {
    if (id < NativeSyncpointCount) DeregisterAction(native_guest_actions[id], handle);
}

void SyncpointManager::DeregisterGuestAction(u32 id, const ActionHandle& handle) {
    if (id < NUM_MAX_SYNCPOINTS) DeregisterAction(guest_action_storage[id], handle);
}
void SyncpointManager::DeregisterHostAction(u32 id, const ActionHandle& handle) {
    if (id < NUM_MAX_SYNCPOINTS) DeregisterAction(host_action_storage[id], handle);
}
void SyncpointManager::IncrementGuest(u32 id) {
    if (id >= NUM_MAX_SYNCPOINTS) {
        LOG_ERROR(HW_GPU, "Ignoring increment of invalid syncpoint {:#x}", id);
        return;
    }
    // Legacy guest/max-like progress is visible as soon as the command
    // processor reaches the increment. Native NS2 completion must not be
    // published here: the Vulkan work preceding this increment may still be
    // in flight, and OunceVK treats an reached producer counter with a stale
    // GPU marker as a fatal completion mismatch.
    Increment(syncpoints_guest[id], wait_guest_cv, guest_action_storage[id],
              std::nullopt, &wrapping_guest_actions[id]);
}
void SyncpointManager::IncrementGuest(u32 id, const std::function<void()>& on_published) {
    if (id >= NUM_MAX_SYNCPOINTS) {
        LOG_ERROR(HW_GPU, "Ignoring increment of invalid syncpoint {:#x}", id);
        return;
    }
    Increment(syncpoints_guest[id], wait_guest_cv, guest_action_storage[id],
              std::nullopt, &wrapping_guest_actions[id], on_published);
}
void SyncpointManager::SetGuestMirror(GuestMirror mirror) {
    std::scoped_lock lk(guard);
    guest_mirror = std::move(mirror);
}
void SyncpointManager::IncrementHost(u32 id) {
    if (id >= NUM_MAX_SYNCPOINTS) return;
    // The host counter retires only behind the renderer fence. Drive the
    // native 64-bit producer count, transfer-memory mirror and GSV actions
    // from this completed value so producer target + GPU marker stay ordered.
    Increment(syncpoints_host[id], wait_host_cv, host_action_storage[id], id);
}
std::optional<u32> SyncpointManager::TryAllocateNativeDisplayRelease() {
    std::scoped_lock lk(guard);
    for (u32 id = NativeDisplayReleaseBegin; id < NativeSyncpointCount; ++id) {
        auto& used = display_release_used[id - NativeDisplayReleaseBegin];
        if (!used && native_guest_actions[id].empty() &&
            native_guest_counts[id].load(std::memory_order_relaxed) < (~u64{0} - 1)) {
            used = true;
            SetNativeShimReservation(id, true);
#ifdef PS5_NATIVE
            std::fprintf(stderr, "EDEN_NS2_SHIM_RESERVE id=0x%x source=display live=1\n", id);
#endif
            return id;
        }
    }
    return {};
}

void SyncpointManager::FreeNativeDisplayRelease(u32 id) {
    if (!IsNativeDisplayReleaseId(id)) return;
    std::scoped_lock lk(guard);
    // Keep an ID quarantined if any unresolved wait remains. Completed
    // thresholds are never reset, including across clean client reuse.
    if (native_guest_actions[id].empty()) {
#ifdef PS5_NATIVE
        std::fprintf(stderr, "EDEN_NS2_SHIM_RESERVE id=0x%x source=display live=0\n", id);
#endif
        SetNativeShimReservation(id, false);
        display_release_used[id - NativeDisplayReleaseBegin] = false;
    }
}

void SyncpointManager::IncrementNativeDisplayRelease(u32 id) {
    if (!IsNativeDisplayReleaseId(id)) return;
    // Reuse the audited native publish/mirror/callback ordering, not the
    // command parser's legacy guest progress or a fabricated GPU fence.
    Increment(display_release_low[id - NativeDisplayReleaseBegin], wait_host_cv,
              display_release_unused_legacy_actions, id);
}

void SyncpointManager::WaitGuest(u32 id, u32 expected) {
    if (id >= NUM_MAX_SYNCPOINTS) return;
    Wait(syncpoints_guest[id], wait_guest_cv, expected);
}
void SyncpointManager::WaitHost(u32 id, u32 expected) {
    if (id >= NUM_MAX_SYNCPOINTS) return;
    Wait(syncpoints_host[id], wait_host_cv, expected);
}

void SyncpointManager::WaitHost(u32 id, u32 expected, std::stop_token stop) {
    if (id >= NUM_MAX_SYNCPOINTS || stop.stop_requested()) return;
    // std::condition_variable cannot wait directly on a stop_token.
    // Register a wakeup for this worker only. The callback takes the SAME
    // mutex as the predicate/wait transition: without it, a stop between
    // predicate evaluation and wait() can be lost and deadlock Shutdown().
    std::stop_callback on_stop(stop, [this] {
        std::scoped_lock lock(guard);
        wait_host_cv.notify_all();
    });
    std::unique_lock lock(guard);
    wait_host_cv.wait(lock, [this, id, expected, &stop] {
        return stop.stop_requested() ||
               syncpoints_host[id].load(std::memory_order_acquire) >= expected;
    });
}

void SyncpointManager::Increment(std::atomic<u32>& syncpoint, std::condition_variable& wait_cv,
                                 std::list<RegisteredAction>& action_storage,
                                 std::optional<u32> mirrored_id,
                                 std::list<RegisteredAction>* wrapping_storage,
                                 const std::function<void()>& on_published) {
    std::unique_lock lk(guard);

    const u32 next_value = syncpoint.load(std::memory_order_relaxed) + 1;
    u64 native_value{};
    if (mirrored_id) {
        native_value = native_guest_counts[*mirrored_id].load(std::memory_order_relaxed) + 1;
    }

    // Adapted from Lichii #2729. Construct the potentially allocating due
    // batch before publishing either counter. Encore also has wrapping and
    // native 64-bit actions, so include all three queues in the preflight.
    bool has_due = !action_storage.empty() &&
                   action_storage.front().expected_value <= next_value;
    if (!has_due && wrapping_storage) {
        has_due = std::ranges::any_of(*wrapping_storage, [next_value](const RegisteredAction& entry) {
            return IsWrappingGuestActionReady(next_value, entry.expected_value);
        });
    }
    if (!has_due && mirrored_id) {
        const auto& native = native_guest_actions[*mirrored_id];
        has_due = std::ranges::any_of(native, [native_value](const RegisteredAction& entry) {
            return IsNativeGuestActionReady(native_value, entry.native_target, entry.native_wide);
        });
    }

    std::optional<DueActions> due;
    if (has_due) {
        due.emplace();
    }

    if (mirrored_id && guest_mirror) {
        // Preserve Encore's existing ordering: transfer-memory mirror first,
        // then host/native counters become observable.
        guest_mirror(*mirrored_id, native_value);
    }
    const u32 new_value{syncpoint.fetch_add(1, std::memory_order_acq_rel) + 1};
    if (mirrored_id) {
        native_guest_counts[*mirrored_id].store(native_value, std::memory_order_release);
    }
    wait_cv.notify_all();
    // No action callback may execute while the submitting owner still holds
    // its external retirement lease. The counter is already visible here.
    if (on_published) on_published();

    if (!due) {
        return;
    }

    auto end = action_storage.begin();
    while (end != action_storage.end() && end->expected_value <= new_value) {
        ++end;
    }
    due->pending.splice(due->pending.end(), action_storage, action_storage.begin(), end);

    if (wrapping_storage) {
        for (auto it = wrapping_storage->begin(); it != wrapping_storage->end();) {
            auto candidate = it++;
            if (IsWrappingGuestActionReady(new_value, candidate->expected_value)) {
                due->pending.splice(due->pending.end(), *wrapping_storage, candidate);
            }
        }
    }
    if (mirrored_id) {
        auto& native = native_guest_actions[*mirrored_id];
        for (auto it = native.begin(); it != native.end();) {
            auto candidate = it++;
            if (IsNativeGuestActionReady(native_value, candidate->native_target,
                                         candidate->native_wide)) {
                due->pending.splice(due->pending.end(), native, candidate);
            }
        }
    }
    if (due->pending.empty()) {
        return;
    }

    // Intrusive registration cannot allocate after the syncpoint publication.
    due_actions.push_back(*due);
    SCOPE_EXIT {
        const bool was_unlocked = !lk.owns_lock();
        if (was_unlocked) {
            lk.lock();
        }
        due_actions.erase(due_actions.iterator_to(*due));
        if (was_unlocked) {
            action_done_cv.notify_all();
            lk.unlock();
        }
    };

    while (!due->pending.empty()) {
        std::function<void()> action{std::move(due->pending.front().action)};
        due->running = due->pending.front().id;
        due->pending.pop_front();
        lk.unlock();
        action();
        action = nullptr;
        lk.lock();
        due->running = 0;
        action_done_cv.notify_all();
    }
}

void SyncpointManager::Wait(std::atomic<u32>& syncpoint, std::condition_variable& wait_cv,
                            u32 expected) {
    const auto pred = [&] { return syncpoint.load(std::memory_order_acquire) >= expected; };
    if (pred()) return;
    std::unique_lock lk(guard);
    wait_cv.wait(lk, pred);
}
} // namespace Tegra::Host1x
