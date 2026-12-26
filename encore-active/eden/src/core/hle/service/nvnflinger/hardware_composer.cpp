// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2024 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
#include <cstdio>
#endif
#ifdef PS5_NATIVE
#include <atomic>
#include <cstdio>
#endif
#include <algorithm>
#include <optional>

#include <boost/container/small_vector.hpp>

#include "core/hle/service/nvdrv/devices/nvdisp_disp0.h"
#include "core/hle/service/nvnflinger/buffer_item.h"
#include "core/hle/service/nvnflinger/buffer_item_consumer.h"
#include "core/hle/service/nvnflinger/hardware_composer.h"
#include "core/hle/service/nvnflinger/hwc_layer.h"
#include "core/hle/service/nvnflinger/ui/graphic_buffer.h"

namespace Service::Nvnflinger {

namespace {

s32 NormalizeSwapInterval(f32* out_speed_scale, s32 swap_interval) {
    if (swap_interval <= 0) {
        // As an extension, treat nonpositive swap interval as speed multiplier.
        if (out_speed_scale) {
            *out_speed_scale = 2.f * (1.f - static_cast<f32>(swap_interval));
        }

        swap_interval = 1;
    }

    if (swap_interval >= 5) {
        // As an extension, treat high swap interval as precise speed control.
        if (out_speed_scale) {
            *out_speed_scale = static_cast<f32>(swap_interval) / 100.f;
        }

        swap_interval = 1;
    }

    return swap_interval;
}

#ifdef PS5_NATIVE
void ComposerLog(std::atomic<u32>& counter, const char* line) {
    const u32 n = counter.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 8 || (n & (n - 1)) == 0) {
        std::fprintf(stderr, "%s count=%u\n", line, n);
    }
    std::fflush(stderr);
}
#endif

} // namespace

HardwareComposer::HardwareComposer() = default;
HardwareComposer::~HardwareComposer() = default;

u32 HardwareComposer::ComposeLocked(f32* out_speed_scale, Display& display,
                                    Nvidia::Devices::nvdisp_disp0& nvdisp) {
#if BOOST_VERSION >= 108100 || __GNUC__ > 12
    boost::container::small_vector<HwcLayer, 2> composition_stack;
#else //TODO: debian stable
    std::vector<HwcLayer> composition_stack;
#endif

    // Set default speed limit to 100%.
    *out_speed_scale = 1.0f;

    // A hidden layer must not ACQUIRE another image, but an image that was
    // acquired while visible still needs its eventual producer release.
    // Always check the previous composite before handling visibility.
    const bool no_visible_layers = std::none_of(
        display.stack.layers.begin(), display.stack.layers.end(),
        [&display](const auto& layer) {
            return layer->visible &&
                   !display.pending_removals.contains(layer->consumer_id);
        });

#ifdef PS5_NATIVE
    {
        static std::atomic<u32> enter_trace{};
        char diag[192];
        std::snprintf(diag, sizeof(diag),
                      "EDEN_COMPOSER_ENTER layers=%zu no_visible=%u frame=%llu",
                      display.stack.layers.size(), no_visible_layers ? 1u : 0u,
                      static_cast<unsigned long long>(m_frame_number));
        ComposerLog(enter_trace, diag);
    }
#endif
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
    std::fputs("EDEN_HOST_FRAME stage=composer_wait_previous_enter\n", stderr);
#endif
    // Vulkan pipeline and view creation may keep an earlier composite in
    // flight. Preserve every acquired GraphicBuffer, slot and fence until
    // the GPU owner reports completion. Never park the VI VSync thread.
    if (!nvdisp.TryWaitForComposite()) {
        return 1;
    }
#ifdef PS5_NATIVE
    {
        static std::atomic<u32> ready_trace{};
        char diag[160];
        std::snprintf(diag, sizeof(diag),
                      "EDEN_COMPOSER_READY layers=%zu no_visible=%u frame=%llu",
                      display.stack.layers.size(), no_visible_layers ? 1u : 0u,
                      static_cast<unsigned long long>(m_frame_number));
        ComposerLog(ready_trace, diag);
    }
#endif
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
    std::fputs("EDEN_HOST_FRAME stage=composer_wait_previous_return\n", stderr);
#endif
    this->ReleaseFramebuffersLocked(display);
    if (no_visible_layers) {
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
        std::fputs("EDEN_HOST_FRAME stage=composer_no_visible_layers\n", stderr);
#endif
        // Previous GPU reads have retired and any already acquired items
        // have been released. Never consume a new hidden-layer image.
        return 1;
    }

    // Determine the number of vsync periods to wait before composing again.
    std::optional<s32> swap_interval{};
    bool has_acquired_buffer{};

    // Acquire all necessary framebuffers.
    for (auto& layer : display.stack.layers) {
        if (!layer->visible ||
            display.pending_removals.contains(layer->consumer_id)) {
            continue;
        }
        auto consumer_id = layer->consumer_id;

        // At 30Hz game / 60Hz HUD cadence this is a hot compositor path.
        // Avoid rechecking an acquired game slot; overlays always try their
        // own fresh-buffer path without a redundant preliminary lookup.
        bool reuse_held = false;
        if (!layer->is_overlay) {
            const auto fb_it = m_framebuffers.find(consumer_id);
            if (fb_it != m_framebuffers.end() && fb_it->second.is_acquired) {
                const u64 frames_since_last_acquire =
                    m_frame_number - fb_it->second.last_acquire_frame;
                const s32 expected_interval =
                    NormalizeSwapInterval(nullptr, fb_it->second.item.swap_interval);
                reuse_held = frames_since_last_acquire < static_cast<u64>(expected_interval);
            }
        }

        // Reuse only a buffer the consumer still owns; otherwise the real
        // acquisition path decides whether a fresh frame is available.
        // Avoid a duplicate find() plus operator[] on every held game frame.
        const auto result = reuse_held
            ? CacheStatus::CachedBufferReused
            : this->CacheFramebufferLocked(*layer, consumer_id);
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> layer_trace{};
            char diag[224];
            std::snprintf(diag, sizeof(diag),
                "EDEN_COMPOSER_LAYER cid=%u status=%u reuse=%u visible=%u overlay=%u frame=%llu",
                static_cast<unsigned>(consumer_id), static_cast<unsigned>(result),
                reuse_held ? 1u : 0u, layer->visible ? 1u : 0u,
                layer->is_overlay ? 1u : 0u,
                static_cast<unsigned long long>(m_frame_number));
            ComposerLog(layer_trace, diag);
        }
#endif

        // If we failed, skip this layer.
        if (result == CacheStatus::NoBufferAvailable) {
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
            std::fputs("EDEN_HOST_FRAME stage=composer_no_buffer\n", stderr);
#endif
            continue;
        }

        // If we acquired a new buffer, we need to present.
        if (result == CacheStatus::BufferAcquired) {
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
            std::fputs("EDEN_HOST_FRAME stage=composer_acquired\n", stderr);
#endif
            has_acquired_buffer = true;
        }

        const auto& buffer = m_framebuffers[consumer_id];
        const auto& item = buffer.item;
        const auto& igbp_buffer = *item.graphic_buffer;

        if (layer->visible) {
            composition_stack.emplace_back(HwcLayer{
                .buffer_handle = igbp_buffer.BufferId(),
                .offset = igbp_buffer.Offset(),
                .format = igbp_buffer.ExternalFormat(),
                .width = igbp_buffer.Width(),
                .height = igbp_buffer.Height(),
                .stride = igbp_buffer.Stride(),
                .z_index = layer->z_index,
                .blending = layer->blending,
                .transform = static_cast<android::BufferTransformFlags>(item.transform),
                .crop_rect = item.crop,
                .acquire_fence = item.fence,
                .layer_stack_mask = layer->layer_stack_mask,
            });
        }

        // Overlay layers run at their own framerate independently of the game.
        // Skip them when calculating the swap interval for the main game.
        if (layer->is_overlay) {
            continue;
        }

        // We need to compose again either before this frame is supposed to
        // be released, or exactly on the vsync period it should be released.
        const s32 item_swap_interval = NormalizeSwapInterval(out_speed_scale, item.swap_interval);

        // TODO: handle cases where swap intervals are relatively prime. So far,
        // only swap intervals of 0, 1 and 2 have been observed, but if 3 were
        // to be introduced, this would cause an issue.
        if (swap_interval) {
            swap_interval = (std::min)(*swap_interval, item_swap_interval);
        } else {
            swap_interval = item_swap_interval;
        }
    }

    // If any new buffers were acquired, we can present.
#ifdef PS5_NATIVE
    {
        static std::atomic<u32> decision_trace{};
        char diag[192];
        std::snprintf(diag, sizeof(diag),
            "EDEN_COMPOSER_DECISION acquired=%u stack=%zu layers=%zu no_visible=%u frame=%llu",
            has_acquired_buffer ? 1u : 0u, composition_stack.size(),
            display.stack.layers.size(), no_visible_layers ? 1u : 0u,
            static_cast<unsigned long long>(m_frame_number));
        ComposerLog(decision_trace, diag);
    }
#endif
    if (has_acquired_buffer && !composition_stack.empty()) {
        // Sort back-to-front: lower z first, higher z last so top-most draws last (on top).
        std::stable_sort(composition_stack.begin(), composition_stack.end(),
                         [&](const HwcLayer& l, const HwcLayer& r) { return l.z_index < r.z_index; });

        // Composite.
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> submit_trace{};
            const u32 n = submit_trace.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 8 || (n & (n - 1)) == 0) {
                std::fprintf(stderr, "EDEN_COMPOSER_SUBMIT count=%u layers=%zu frame=%llu\n",
                             n, composition_stack.size(),
                             static_cast<unsigned long long>(m_frame_number));
                const size_t limit = (std::min)(composition_stack.size(), size_t{8});
                for (size_t i = 0; i < limit; ++i) {
                    const auto& hwc = composition_stack[i];
                    std::fprintf(stderr,
                        "EDEN_COMPOSER_HWC count=%u idx=%zu handle=%llu off=%llu %lldx%lld stride=%lld fmt=%u z=%d blend=%u fence_num=%u\n",
                        n, i, static_cast<unsigned long long>(hwc.buffer_handle),
                        static_cast<unsigned long long>(hwc.offset),
                        static_cast<long long>(hwc.width), static_cast<long long>(hwc.height),
                        static_cast<long long>(hwc.stride),
                        static_cast<unsigned>(hwc.format),
                        static_cast<int>(hwc.z_index),
                        static_cast<unsigned>(hwc.blending),
                        static_cast<unsigned>(hwc.acquire_fence.num_fences));
                }
            }
        }
#endif
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
        std::fputs("EDEN_HOST_FRAME stage=composer_submit_enter\n", stderr);
#endif
        nvdisp.Composite(composition_stack);
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
        std::fputs("EDEN_HOST_FRAME stage=composer_submit_return\n", stderr);
#endif
    }

    // Advance by 1 frame (60 FPS compositing)
    m_frame_number += 1;

    return 1;
}

void HardwareComposer::ReleaseFramebuffersLocked(Display& display) {
    for (auto& [layer_id, framebuffer] : m_framebuffers) {
        if (!framebuffer.is_acquired) {
            continue;
        }

        const auto layer = display.stack.FindLayer(layer_id);
        if (!layer) {
            continue;
        }

        // Hidden layers no longer contribute to any future composition. Once
        // the previous GPU composite is retired, release their held buffer
        // immediately rather than waiting on a frozen frame counter.
        if (layer->visible && !layer->is_overlay &&
            framebuffer.release_frame_number > m_frame_number) {
            continue;
        }

        layer->buffer_item_consumer->ReleaseBuffer(framebuffer.item, android::Fence::NoFence());
        framebuffer.is_acquired = false;
    }
}

void HardwareComposer::RemoveLayerLocked(Display& display, ConsumerId consumer_id) {
    // Check if we are tracking a slot with this consumer_id.
    const auto it = m_framebuffers.find(consumer_id);
    if (it == m_framebuffers.end()) {
        return;
    }

    // Try to release the buffer item.
    const auto layer = display.stack.FindLayer(consumer_id);
    if (layer && it->second.is_acquired) {
        layer->buffer_item_consumer->ReleaseBuffer(it->second.item, android::Fence::NoFence());
    }

    // Erase the slot.
    m_framebuffers.erase(it);
}

bool HardwareComposer::TryAcquireFramebufferLocked(Layer& layer, Framebuffer& framebuffer) {
    // Attempt the update.
    const auto status = layer.buffer_item_consumer->AcquireBuffer(&framebuffer.item, {}, false);
    if (status != android::Status::NoError) {
        return false;
    }

    // We succeeded, so set the new release frame info.
    const s32 swap_interval = layer.is_overlay ? 1 : NormalizeSwapInterval(nullptr, framebuffer.item.swap_interval);
    framebuffer.release_frame_number = m_frame_number + swap_interval;
    framebuffer.last_acquire_frame = m_frame_number;
    framebuffer.is_acquired = true;

    return true;
}

HardwareComposer::CacheStatus HardwareComposer::CacheFramebufferLocked(Layer& layer,
                                                                       ConsumerId consumer_id) {
    // Check if this framebuffer is already present.
    const auto it = m_framebuffers.find(consumer_id);
    if (it != m_framebuffers.end()) {
        // If it's currently still acquired, we are done.
        if (it->second.is_acquired) {
            return CacheStatus::CachedBufferReused;
        }

        // Try to acquire a new item.
        if (this->TryAcquireFramebufferLocked(layer, it->second)) {
            // We got a new item.
            return CacheStatus::BufferAcquired;
        }
        // The previous buffer was already RELEASED to the producer. If no
        // replacement is ready it can no longer be safely sampled: the
        // producer may be writing into it. Reuse is legal only while acquired.
        return CacheStatus::NoBufferAvailable;
    }

    // Framebuffer is not present, so try to create it.
    Framebuffer framebuffer{};

    if (this->TryAcquireFramebufferLocked(layer, framebuffer)) {
        // Move the buffer item into a new slot.
        m_framebuffers.emplace(consumer_id, std::move(framebuffer));

        // We succeeded.
        return CacheStatus::BufferAcquired;
    }

    // We couldn't acquire the buffer item, so don't create a slot.
    return CacheStatus::NoBufferAvailable;
}

} // namespace Service::Nvnflinger
