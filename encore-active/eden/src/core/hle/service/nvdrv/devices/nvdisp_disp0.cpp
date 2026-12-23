// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
#include <cstdio>
#endif
#include <algorithm>
#include <limits>

#include <boost/container/small_vector.hpp>

#include "common/adpf.h"
#include "common/assert.h"
#include "common/logging.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/hle/service/nvdrv/core/container.h"
#include "core/hle/service/nvdrv/core/nvmap.h"
#include "core/hle/service/nvdrv/devices/nvdisp_disp0.h"
#include "core/hle/service/nvdrv/devices/native_gpu_process_registry.h"
#include "core/perf_stats.h"
#include "video_core/gpu.h"
#include "video_core/host1x/syncpoint_manager.h"

namespace Service::Nvidia::Devices {

namespace {

Tegra::BlendMode ConvertBlending(Service::Nvnflinger::LayerBlending blending) {
    switch (blending) {
    case Service::Nvnflinger::LayerBlending::None:
    default:
        return Tegra::BlendMode::Opaque;
    case Service::Nvnflinger::LayerBlending::Premultiplied:
        return Tegra::BlendMode::Premultiplied;
    case Service::Nvnflinger::LayerBlending::Coverage:
        return Tegra::BlendMode::Coverage;
    }
}

} // namespace

nvdisp_disp0::nvdisp_disp0(Core::System& system_, NvCore::Container& core)
    : nvdevice{system_}, container{core}, nvmap{core.GetNvMapFile()} {}
nvdisp_disp0::~nvdisp_disp0() = default;

NvResult nvdisp_disp0::Ioctl1(DeviceFD fd, Ioctl command, std::span<const u8> input,
                              std::span<u8> output) {
    UNIMPLEMENTED_MSG("Unimplemented ioctl={:08X}", command.raw);
    return NvResult::NotImplemented;
}

NvResult nvdisp_disp0::Ioctl2(DeviceFD fd, Ioctl command, std::span<const u8> input,
                              std::span<const u8> inline_input, std::span<u8> output) {
    UNIMPLEMENTED_MSG("Unimplemented ioctl={:08X}", command.raw);
    return NvResult::NotImplemented;
}

NvResult nvdisp_disp0::Ioctl3(DeviceFD fd, Ioctl command, std::span<const u8> input,
                              std::span<u8> output, std::span<u8> inline_output) {
    UNIMPLEMENTED_MSG("Unimplemented ioctl={:08X}", command.raw);
    return NvResult::NotImplemented;
}

void nvdisp_disp0::OnOpen(NvCore::SessionId session_id, DeviceFD fd) {}
void nvdisp_disp0::OnClose(DeviceFD fd) {}

void nvdisp_disp0::Composite(std::span<const Nvnflinger::HwcLayer> sorted_layers) {
    std::vector<Tegra::FramebufferConfig> output_layers;
    std::vector<Service::Nvidia::NvFence> output_fences;
    output_layers.reserve(sorted_layers.size());
    output_fences.reserve(sorted_layers.size());

    for (auto& layer : sorted_layers) {
        // A guest fence can have a nonnegative ID outside Host1x's legacy
        // 0..191 allocation pool. RegisterGuestAction silently returns zero
        // for it WITHOUT running its callback: the composite never completes
        // and VI2 permanently retains the acquired GraphicBuffers.
        //
        // Reject the whole layer on malformed fence metadata, not just its
        // fence: ignoring an unsignaled fence would permit an early GPU read.
        const auto& acquire = layer.acquire_fence;
        const size_t num_fences = static_cast<size_t>(acquire.num_fences);
        if (num_fences > acquire.fences.size()) {
            continue;
        }
        const size_t first_fence = output_fences.size();
        bool invalid_fence = false;
        for (size_t i = 0; i < num_fences; ++i) {
            const auto& fence = acquire.fences[i];
            if (fence.id < 0) {
                continue; // Standard NoFence sentinel.
            }
            if (static_cast<u32>(fence.id) >=
                Tegra::Host1x::SyncpointManager::NUM_MAX_SYNCPOINTS) {
                invalid_fence = true;
                break;
            }
            output_fences.push_back(fence);
        }
        if (invalid_fence) {
            // Other layers' fences remain intact; no partial registration
            // from this layer can block or prematurely unlock a composite.
            output_fences.resize(first_fence);
            continue;
        }

        // A missing/unpinned/retired NvMap handle has no valid SMMU
        // framebuffer. GetHandleAddress() silently maps that failure to
        // address zero, which would otherwise reach R08 as a black guest
        // frame. Inspect the handle under its own allocation/unmap mutex:
        // the handles-map lock alone does not protect d_address.
        const auto handle = nvmap.GetHandle(layer.buffer_handle);
        u64 buffer_address{};
        NvCore::SessionId session_id{};
        if (handle) {
            std::scoped_lock lock{handle->mutex};
            // An unpinned NVMap SMMU address can remain nonzero in the
            // eviction queue, but its mapping is reclaimable by any new
            // pin. Never submit that stale address to async presentation.
            // Also reject an out-of-range layer offset before GPU sampling.
            if (handle->allocated && !handle->native_retired &&
                handle->pins > 0 && layer.offset < handle->size &&
                handle->d_address <= std::numeric_limits<u64>::max() - layer.offset) {
                buffer_address = handle->d_address;
                session_id = handle->session_id;
            }
        }
        if (!buffer_address) {
            // Reject the whole frame layer, including the fences already
            // staged for it; other valid layers retain their dependencies.
            output_fences.resize(first_fence);
            continue;
        }

        // Native VI2 reaches this common compositor through BufferQueue.
        // Recover the NvMap session owner without changing graphic-buffer ABI.
        bool native_tiling = false;
        if (const auto* session = container.GetSession(session_id);
            session && session->process) {
            native_tiling =
                NativeGpuProcessRegistry::Instance().Contains(session->process);
        }
        output_layers.emplace_back(Tegra::FramebufferConfig{
            .address = buffer_address,
            .offset = layer.offset,
            .width = layer.width,
            .height = layer.height,
            .stride = layer.stride,
            .pixel_format = layer.format,
            .transform_flags = layer.transform,
            .crop_rect = layer.crop_rect,
            .blending = ConvertBlending(layer.blending),
            .native_tiling = native_tiling,
            .layer_stack_mask = layer.layer_stack_mask,
        });

    }

    // All submitted layers may have been rejected because their acquire
    // fences were malformed. Never turn that empty, unowned set into a
    // renderer composite: the native R08 draws a blank swapchain frame for
    // an empty layer stack, and a rejected guest frame is not a present.
    if (output_layers.empty()) {
        return;
    }

#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
    std::fputs("EDEN_HOST_FRAME stage=nvdisp_request_enter\n", stderr);
#endif
    system.GPU().RequestComposite(std::move(output_layers), std::move(output_fences));
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
    std::fputs("EDEN_HOST_FRAME stage=nvdisp_request_return\n", stderr);
#endif
    Common::ADPF::ReportFrameInterval();
    system.SpeedLimiter().DoSpeedLimiting(system.CoreTiming().GetGlobalTimeUs());
    system.GetPerfStats().EndSystemFrame();
    system.GetPerfStats().BeginSystemFrame();
}

bool nvdisp_disp0::TryWaitForComposite() {
    return system.GPU().TryWaitForComposite();
}

void nvdisp_disp0::WaitForComposite() {
    system.GPU().WaitForComposite();
}

Kernel::KEvent* nvdisp_disp0::QueryEvent(u32 event_id) {
    LOG_CRITICAL(Service_NVDRV, "Unknown DISP Event {}", event_id);
    return nullptr;
}

} // namespace Service::Nvidia::Devices
