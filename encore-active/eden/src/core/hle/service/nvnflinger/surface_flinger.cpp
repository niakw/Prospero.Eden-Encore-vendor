// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2024 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
#include <cstdio>
#endif
#include <algorithm>

#include "core/core.h"
#include "core/hle/service/nvdrv/devices/nvdisp_disp0.h"
#include "core/hle/service/nvdrv/nvdrv_interface.h"
#include "core/hle/service/nvnflinger/display.h"
#include "core/hle/service/nvnflinger/hos_binder_driver_server.h"
#include "core/hle/service/nvnflinger/surface_flinger.h"
#include "core/hle/service/sm/sm.h"

#include "core/hle/service/nvnflinger/buffer_queue_consumer.h"
#include "core/hle/service/nvnflinger/buffer_queue_core.h"
#include "core/hle/service/nvnflinger/buffer_queue_producer.h"

namespace Service::Nvnflinger {

SurfaceFlinger::SurfaceFlinger(Core::System& system, HosBinderDriverServer& server)
    : m_system(system), m_server(server), m_context(m_system, "SurfaceFlinger") {
    nvdrv = m_system.ServiceManager().GetService<Nvidia::NVDRV>("nvdrv:s", true)->GetModule();
    disp_fd = nvdrv->Open("/dev/nvdisp_disp0", {});
}

SurfaceFlinger::~SurfaceFlinger() {
    nvdrv->Close(disp_fd);
}

void SurfaceFlinger::AddDisplay(u64 display_id) {
    // A display ID must identify exactly one stack and buffer owner.
    if (FindDisplay(display_id) != nullptr) {
        return;
    }
    m_displays.emplace_back(display_id);
}

void SurfaceFlinger::MarkGpuRetiredForServiceTeardown() {
    // The normal close/reopen path still waits for the real Vulkan queue.
    // This phase is entered only by the VI container destructor after the
    // selected Core::System has destroyed the GPU/renderer and waited idle.
    m_gpu_retired_for_service_teardown = m_system.IsShuttingDown();
}

void SurfaceFlinger::RemoveDisplay(u64 display_id) {
    if (m_system.IsShuttingDown() && !m_gpu_retired_for_service_teardown) {
        // Shutdown was requested but the renderer still owns its images.
        // Leave the stack for the final post-GPU service destructor.
        return;
    }
    // Closing a display must release the previously acquired BufferQueue slots.
    // A bare erase leaves the compositor holding them forever. Wait for the
    // prior GPU composite first: freeing a live image would corrupt its fence.
    for (auto& display : m_displays) {
        if (display.id != display_id) {
            continue;
        }
        if (!display.stack.layers.empty()) {
            if (!m_gpu_retired_for_service_teardown) {
                nvdrv->GetDevice<Nvidia::Devices::nvdisp_disp0>(disp_fd)->WaitForComposite();
            }
            for (const auto& layer : display.stack.layers) {
                const s32 id = layer->consumer_id;
                // Layers and their acquired GPU buffer are shared between
                // display stacks. Destroying one display must not revoke a
                // surviving display's ownership of that same buffer.
                const bool still_attached = std::any_of(
                    m_displays.begin(), m_displays.end(),
                    [&display, id](auto& other) {
                        return &other != &display &&
                               other.stack.FindLayer(id) != nullptr;
                    });
                if (!still_attached) {
                    m_composer.RemoveLayerLocked(display, id);
                }
            }
            display.stack.layers.clear();
            display.pending_removals.clear();
        }
        break;
    }
    std::erase_if(m_displays, [&](auto& display) { return display.id == display_id; });
}

bool SurfaceFlinger::ComposeDisplay(s32* out_swap_interval, f32* out_compose_speed_scale,
                                    u64 display_id) {
    auto* const display = this->FindDisplay(display_id);
    if (!display || m_system.IsShuttingDown()) {
        // The global stop token can fire before the renderer is destroyed.
        // No VSync path may access the GPU in that interval.
        return false;
    }
    auto* const gpu = nvdrv->GetDevice<Nvidia::Devices::nvdisp_disp0>(disp_fd);
    // CloseLayer cannot park the VI service lock behind a guest GPU fence.
    // Keep an invisible consumer in the display stack until the VSync owner
    // observes the *real* composite GPU retirement, then return its image
    // to the producer before any new composition can be submitted.
    if (!display->pending_removals.empty()) {
        if (!gpu->TryWaitForComposite()) {
            // Do not feed another ready layer into the compositor while a
            // closed one is awaiting retirement: continuous new presents
            // could otherwise indefinitely postpone the deferred close.
            *out_swap_interval = 1;
            *out_compose_speed_scale = 1.0f;
            return true;
        }
        auto& layers = display->stack.layers;
        for (auto it = layers.begin(); it != layers.end();) {
            if (display->pending_removals.contains((*it)->consumer_id)) {
                const s32 id = (*it)->consumer_id;
                // The same BufferItemConsumer may be attached elsewhere.
                // Only its last display is allowed to release its shared
                // acquired slot after the GPU composite retires.
                const bool still_attached = std::any_of(
                    m_displays.begin(), m_displays.end(),
                    [display, id](auto& other) {
                        return &other != display &&
                               other.stack.FindLayer(id) != nullptr;
                    });
                if (!still_attached) {
                    m_composer.RemoveLayerLocked(*display, id);
                }
                it = layers.erase(it);
            } else {
                ++it;
            }
        }
        display->pending_removals.clear();
    }
    if (!display->stack.HasLayers()) {
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
        std::fputs("EDEN_HOST_FRAME stage=surface_no_layers\n", stderr);
#endif
        return false;
    }

#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
    std::fputs("EDEN_HOST_FRAME stage=surface_compose_enter\n", stderr);
#endif
    *out_swap_interval =
        m_composer.ComposeLocked(out_compose_speed_scale, *display,
                                 *gpu);
    return true;
}

void SurfaceFlinger::CreateLayer(s32 consumer_binder_id) {
    auto binder = std::static_pointer_cast<android::BufferQueueConsumer>(
        m_server.TryGetBinder(consumer_binder_id));
    if (!binder) {
        return;
    }

    auto buffer_item_consumer = std::make_shared<android::BufferItemConsumer>(std::move(binder));
    buffer_item_consumer->Connect(false);

    m_layers.layers.emplace_back(
        std::make_shared<Layer>(std::move(buffer_item_consumer), consumer_binder_id));
}

void SurfaceFlinger::DestroyLayer(s32 consumer_binder_id) {
    // Container::OnTerminate destroys layers without CloseLayerLocked.
    // Remove any such still-stacked layer before dropping the master owner;
    // otherwise a display retains the shared_ptr AND an acquired image slot.
    for (auto& display : m_displays) {
        const auto attached = std::find_if(display.stack.layers.begin(),
                                           display.stack.layers.end(),
                                           [&](const auto& layer) {
                                               return layer->consumer_id == consumer_binder_id;
                                           });
        if (attached != display.stack.layers.end()) {
            RemoveLayerFromDisplayStack(display.id, consumer_binder_id);
        }
    }
    std::erase_if(m_layers.layers,
                  [&](auto& layer) { return layer->consumer_id == consumer_binder_id; });
}

void SurfaceFlinger::AddLayerToDisplayStack(u64 display_id, s32 consumer_binder_id) {
    auto* const display = this->FindDisplay(display_id);
    auto layer = this->FindLayer(consumer_binder_id);

    if (!display || !layer) {
        return;
    }

    // A layer is identified by its consumer binder within a display stack.
    // Duplicate insertion would compose the same acquired BufferItem twice on
    // each refresh and could needlessly retain an otherwise released slot.
    if (const auto attached = std::find_if(
            display->stack.layers.begin(), display->stack.layers.end(),
            [consumer_binder_id](const auto& layer) {
                return layer->consumer_id == consumer_binder_id;
            }); attached != display->stack.layers.end()) {
        // A close/reopen race cancels only this display's pending
        // removal; other displays retain their own lifecycle.
        if (*attached == layer) {
            display->pending_removals.erase(consumer_binder_id);
        }
        return;
    }

    display->stack.layers.emplace_back(std::move(layer));
}

void SurfaceFlinger::RemoveLayerFromDisplayStack(u64 display_id, s32 consumer_binder_id) {
    auto* const display = this->FindDisplay(display_id);
    if (!display) {
        return;
    }

    const auto attached = std::find_if(display->stack.layers.begin(),
                                       display->stack.layers.end(),
                                       [&](const auto& layer) {
                                           return layer->consumer_id == consumer_binder_id;
                                       });
    if (attached == display->stack.layers.end()) {
        return;
    }
    // CloseLayer can be called while a Vulkan composite is awaiting a guest
    // fence. A blocking wait here would hold VI::Container::m_lock and can
    // prevent the guest from making the progress required by that fence.
    // Retain the actual BufferItemConsumer and queued image until VSync
    // observes complete GPU retirement, never only CPU command submission.
    if (!m_gpu_retired_for_service_teardown) {
        if (display->pending_removals.contains(consumer_binder_id) ||
            m_system.IsShuttingDown()) {
            // Guest/stop-token close while Vulkan may still be in flight:
            // never release or consult a potentially destroyed GPU owner.
            display->pending_removals.insert(consumer_binder_id);
            return;
        }
        auto* const gpu = nvdrv->GetDevice<Nvidia::Devices::nvdisp_disp0>(disp_fd);
        if (!gpu->TryWaitForComposite()) {
            // This display's compositor excludes the layer until retirement.
            display->pending_removals.insert(consumer_binder_id);
            return;
        }
    }
    // Final service teardown is only reached after GPU/renderer destruction.
    const bool still_attached = std::any_of(
        m_displays.begin(), m_displays.end(),
        [display, consumer_binder_id](auto& other) {
            return &other != display &&
                   other.stack.FindLayer(consumer_binder_id) != nullptr;
        });
    if (!still_attached) {
        m_composer.RemoveLayerLocked(*display, consumer_binder_id);
    }
    std::erase_if(display->stack.layers,
                  [&](auto& layer) { return layer->consumer_id == consumer_binder_id; });
}

void SurfaceFlinger::SetLayerVisibility(s32 consumer_binder_id, bool visible) {
    if (const auto layer = this->FindLayer(consumer_binder_id); layer != nullptr) {
        layer->visible = visible;
        return;
    }
}

void SurfaceFlinger::SetLayerBlending(s32 consumer_binder_id, LayerBlending blending) {
    if (const auto layer = this->FindLayer(consumer_binder_id); layer != nullptr) {
        layer->blending = blending;
        return;
    }
}

void SurfaceFlinger::SetLayerStackMask(s32 consumer_binder_id, u32 layer_stack_mask) {
    if (const auto layer = this->FindLayer(consumer_binder_id); layer != nullptr) {
        layer->layer_stack_mask = layer_stack_mask;
        LOG_DEBUG(Service_VI, "Layer {} stack mask set to {:#x}", consumer_binder_id,
                  layer_stack_mask);
    }
}

void SurfaceFlinger::SetLayerIsOverlay(s32 consumer_binder_id, bool is_overlay) {
    if (const auto layer = this->FindLayer(consumer_binder_id); layer != nullptr) {
        layer->is_overlay = is_overlay;
        LOG_DEBUG(Service_VI, "Layer {} marked as overlay: {}", consumer_binder_id, is_overlay);
    }
}

Display* SurfaceFlinger::FindDisplay(u64 display_id) {
    for (auto& display : m_displays) {
        if (display.id == display_id) {
            return &display;
        }
    }

    return nullptr;
}

std::shared_ptr<Layer> SurfaceFlinger::FindLayer(s32 consumer_binder_id) {
    for (auto& layer : m_layers.layers) {
        if (layer->consumer_id == consumer_binder_id) {
            return layer;
        }
    }

    return nullptr;
}

void SurfaceFlinger::CreateBufferQueue(s32* out_consumer_binder_id, s32* out_producer_binder_id) {
    auto& nvmap = nvdrv->GetContainer().GetNvMapFile();
    auto core = std::make_shared<android::BufferQueueCore>();
    auto producer = std::make_shared<android::BufferQueueProducer>(m_context, core, nvmap);
    auto consumer = std::make_shared<android::BufferQueueConsumer>(core);

    *out_consumer_binder_id = m_server.RegisterBinder(std::move(consumer));
    *out_producer_binder_id = m_server.RegisterBinder(std::move(producer));
}

void SurfaceFlinger::DestroyBufferQueue(s32 consumer_binder_id, s32 producer_binder_id) {
    m_server.UnregisterBinder(producer_binder_id);
    m_server.UnregisterBinder(consumer_binder_id);
}

} // namespace Service::Nvnflinger
