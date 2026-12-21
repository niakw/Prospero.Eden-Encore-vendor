// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Ported from Eglantine #1302: size the render playback queue to observed
// host callback demand.

#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include "common/common_types.h"

namespace AudioCore::Sink {

class RenderCallbackDemand {
public:
    static constexpr u32 HistoryCallbacks = 512;

    void Observe(u64 frames) noexcept {
        window_max = (std::max)(window_max, frames);
        if (++window_callbacks == HistoryCallbacks) {
            previous_max = window_max;
            window_max = 0;
            window_callbacks = 0;
        }
        const u64 request = (std::max)(window_max, previous_max);
        if (request != request_frames.load(std::memory_order_relaxed)) {
            request_frames.store(request, std::memory_order_relaxed);
        }
    }

    [[nodiscard]] u64 RequestFrames() const noexcept {
        return request_frames.load(std::memory_order_relaxed);
    }

private:
    u64 window_max{};
    u64 previous_max{};
    u32 window_callbacks{};
    std::atomic<u64> request_frames{};
};

[[nodiscard]] constexpr u32 ComputePlaybackQueueLimit(u64 request_frames, u32 target_frames,
                                                      u32 device_channels,
                                                      std::size_t ring_capacity_samples,
                                                      u32 minimum_blocks,
                                                      u32 extra_blocks) noexcept {
    const u64 block_samples = static_cast<u64>(target_frames) * device_channels;
    if (block_samples == 0) {
        return 0;
    }
    const u64 ring_blocks = static_cast<u64>(ring_capacity_samples) / block_samples;
    const u64 reserved_blocks = 1 + static_cast<u64>(extra_blocks);
    const u64 usable_ring_blocks =
        ring_blocks > reserved_blocks ? ring_blocks - reserved_blocks : 0;
    const u64 request_blocks =
        (request_frames + target_frames - 1) / target_frames + 1;
    const u64 blocks = (std::max)(request_blocks, static_cast<u64>(minimum_blocks));
    return static_cast<u32>((std::min)({blocks, usable_ring_blocks, u64{64}}));
}

} // namespace AudioCore::Sink
