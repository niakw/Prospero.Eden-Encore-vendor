// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <memory>
#include <stdexcept>

#include "common/assert.h"
#include "core/core.h"
#include "video_core/control/channel_state.h"
#include "video_core/control/scheduler.h"
#include "video_core/gpu.h"

namespace Tegra::Control {

bool Scheduler::HasCpuBlockedNativeChannels() const {
    // The pending list owns channel lifetime, not mutable pusher state.
    // Match the GPU -> pending lock order without blocking Present behind
    // dispatch/replay. A contested sample is not proof of a CPU dependency;
    // the bounded VI2 wait will sample again.
    const std::unique_lock gpu_lock(gpu_submit_guard, std::try_to_lock);
    if (!gpu_lock.owns_lock()) {
        return false;
    }
    const std::unique_lock lock(pending_guard, std::try_to_lock);
    if (!lock.owns_lock()) {
        return false;
    }
    return std::ranges::any_of(
        pending_native_channels,
        [](const std::shared_ptr<ChannelState>& state) {
            return state && state->payload &&
                   state->payload->dma_pusher.HasCpuBlockedNativeAcquire();
        });
}

void Scheduler::Push(GPU& gpu, s32 channel, CommandList&& entries) {
    {
        // Hold a SHARED channel epoch lease through submission. Channel
        // re-registration must not retire the old owner while a GPU worker
        // is still dispatching its commands. Independent readers retain
        // concurrency; only replacement needs the exclusive lease.
        std::shared_lock epoch_lock(scheduling_guard);
        const auto it = channels.find(channel);
        if (it == channels.end() || !it->second || !it->second->payload)
            throw std::runtime_error("Native GPFIFO: missing channel owner");
        const auto channel_state = it->second;
        auto& pusher = channel_state->payload->dma_pusher;
        // GPU::BindChannel mutates a single shared GPU execution context.
        // Concurrent native channel submissions and semaphore replay must
        // not interleave a bind with another owner's DispatchCalls.
        {
            const std::scoped_lock gpu_lock(gpu_submit_guard);
            gpu.BindChannel(channel_state->bind_id);
            pusher.Push(std::move(entries));
            pusher.DispatchCalls();
            // Publish the parked state while the GPU execution lease still
            // protects the pusher. A concurrent replay must not change it.
            const std::scoped_lock pending_lock(pending_guard);
            if (pusher.HasPendingNativeAcquire() &&
                std::find(pending_native_channels.begin(), pending_native_channels.end(),
                          channel_state) == pending_native_channels.end()) {
                pending_native_channels.push_back(channel_state);
            }
        }
    }
    // Do not hold the scheduling lease while replaying other channels.
    if (HasPendingNativeChannels())
        ResumePendingNative(gpu);
}

void Scheduler::ResumePendingNative(GPU& gpu) {
    // Lock GPU execution BEFORE the pending list, matching Push's order:
    // dispatch from a parked channel cannot race another channel's bind.
    const std::scoped_lock gpu_lock(gpu_submit_guard);
    // No stale-generation retire may mutate the pending vector while a
    // worker is retrying or dispatching a parked native GPFIFO channel.
    const std::scoped_lock pending_lock(pending_guard);
    // Give each parked channel one turn, then return to the GPU worker queue.
    // A satisfied acquire is not proof that DispatchCalls can advance: the
    // pusher can be disabled/empty or park again immediately. Retrying to a
    // fixed point here can starve later SubmitList/tick/retire commands that
    // are themselves required to make another channel progress. The worker
    // polls this list again while any native channel remains pending.
    for (const auto& state : pending_native_channels) {
        auto& pusher = state->payload->dma_pusher;
        if (!pusher.system.IsPoweredOn()) {
            return;
        }
        if (!pusher.HasPendingNativeAcquire() || !pusher.CanDispatch()) {
            continue;
        }
        // The acquire itself performs coherent rasterizer reads/flushes.
        // Bind the parked owner before those operations, not only before
        // DispatchCalls: another channel may have been bound meanwhile.
        gpu.BindChannel(state->bind_id);
        if (!pusher.ResumeNativeAcquire()) {
            continue;
        }
        pusher.DispatchCalls();
    }
    std::erase_if(pending_native_channels, [](const auto& state) {
        return !state->payload->dma_pusher.HasPendingNativeAcquire();
    });
}

void Scheduler::DeclareChannel(std::shared_ptr<ChannelState> new_channel) {
    if (!new_channel || !new_channel->payload)
        throw std::runtime_error("Native GPFIFO: invalid channel owner");
    const s32 channel = new_channel->bind_id;
    std::unique_lock epoch_lock(scheduling_guard);
    const std::scoped_lock pending_lock(pending_guard);
    const auto existing = channels.find(channel);
    if (existing != channels.end()) {
        if (existing->second == new_channel)
            return; // Same live owner: never discard its pending wait.
        // A driver can reuse the bind ID after process/channel teardown.
        // The old generation must not resume a parked semaphore against
        // the new owner's GPU binding, or publish an obsolete guest fence.
        const auto retired = existing->second;
        std::erase(pending_native_channels, retired);
        existing->second = std::move(new_channel);
    } else {
        channels.emplace(channel, std::move(new_channel));
    }
}

void Scheduler::RetireChannel(const ChannelState* old_channel) {
    if (!old_channel) return;
    // Match Push's epoch -> GPU -> pending lock hierarchy. A concurrent
    // push or parked semaphore replay must never observe a freed payload.
    std::unique_lock epoch_lock(scheduling_guard);
    const std::scoped_lock gpu_lock(gpu_submit_guard);
    const std::scoped_lock pending_lock(pending_guard);
    const auto it = channels.find(old_channel->bind_id);
    if (it == channels.end() || it->second.get() != old_channel)
        return; // Do not retire a new owner after bind-id reuse.
    std::erase(pending_native_channels, it->second);
    channels.erase(it);
}

} // namespace Tegra::Control
