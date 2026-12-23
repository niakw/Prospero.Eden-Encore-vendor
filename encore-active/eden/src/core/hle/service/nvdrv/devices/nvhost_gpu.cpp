// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <new>
#include <atomic>
#include <cstdio>
#include "common/assert.h"
#include "common/logging.h"
#include "core/core.h"
#include "core/hle/kernel/k_event.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/service/nvdrv/core/container.h"
#include "core/hle/service/nvdrv/core/nvmap.h"
#include "core/hle/service/nvdrv/core/syncpoint_manager.h"
#include "core/hle/service/nvdrv/devices/ioctl_serialization.h"
#include "core/hle/service/nvdrv/devices/nvhost_gpu.h"
#include "core/hle/service/nvdrv/devices/nvhost_as_gpu.h"
#include "core/hle/service/nvdrv/devices/native_gpu_context.h"
#include "core/hle/service/nvdrv/devices/native_gpu_process_registry.h"
#include "core/hle/service/nvdrv/devices/native_gpu_channel_registry.h"
#include "core/hle/service/nvdrv/devices/native_gpu_submission.h"
#include "core/hle/service/nvdrv/nvdrv.h"
#include "core/memory.h"
#include "video_core/control/channel_state.h"
#include "video_core/engines/puller.h"
#include "video_core/gpu.h"
#include "video_core/host1x/host1x.h"
#include "video_core/memory_manager.h"
#ifdef PS5_NATIVE
#include "gpu_failure.h"
#endif
// GPU pushbuffer and syncpoint method types come from dma_pusher.h.

#ifdef PS5_NATIVE
extern "C" bool eden_native_detailed_logging() noexcept __attribute__((weak));
#endif

namespace Service::Nvidia::Devices {
namespace {
// Lichii 46c3ee5010 / upstream 8799a851: the common native submission
// path normally carries far fewer than 512 GPFIFO headers. Keep them in
// the ioctl wrapper's inline storage and spill only exceptional large lists.
constexpr size_t GpfifoInlineEntries = 512;
#ifdef PS5_NATIVE
constexpr unsigned GpfifoTraceLimit = 32;
std::atomic<unsigned> g_gpfifo_route_trace{0};
std::atomic<unsigned> g_gpfifo_base_trace{0};
std::atomic<unsigned> g_gpfifo_impl_trace{0};

[[nodiscard]] bool NextDetailedGpfifoTrace(std::atomic<unsigned>& counter,
                                           unsigned& ticket) noexcept {
    if (!eden_native_detailed_logging || !eden_native_detailed_logging())
        return false;
    ticket = counter.fetch_add(1, std::memory_order_relaxed) + 1;
    return ticket <= GpfifoTraceLimit;
}
#endif

Tegra::CommandHeader BuildFenceAction(Tegra::Engines::Puller::FenceOperation op, u32 syncpoint_id) {
    Tegra::Engines::Puller::FenceAction result{};
    result.op.Assign(op);
    result.syncpoint_id.Assign(syncpoint_id);
    return {result.raw};
}
} // namespace

nvhost_gpu::nvhost_gpu(Core::System& system_, EventInterface& events_interface_,
                       NvCore::Container& core_)
    : nvdevice{system_}, events_interface{events_interface_}, core{core_},
      syncpoint_manager{core_.GetSyncpointManager()}, nvmap{core.GetNvMapFile()} {
    // Reserve a real syncpoint before allocating a GPU channel or events.
    // Retired IDs may still be owned by Vulkan callbacks; zero is a sentinel,
    // never a usable channel fence. The Module builder refuses this object.
    channel_syncpoint = syncpoint_manager.TryAllocateSyncpoint(false);
    if (channel_syncpoint == 0) return;
    try {
        sm_exception_breakpoint_int_report_event =
            events_interface.CreateEvent("GpuChannelSMExceptionBreakpointInt");
        sm_exception_breakpoint_pause_report_event =
            events_interface.CreateEvent("GpuChannelSMExceptionBreakpointPause");
        error_notifier_event = events_interface.CreateEvent("GpuChannelErrorNotifier");
        if (!sm_exception_breakpoint_int_report_event ||
            !sm_exception_breakpoint_pause_report_event || !error_notifier_event) {
            throw std::bad_alloc{};
        }
    } catch (...) {
        if (error_notifier_event) events_interface.FreeEvent(error_notifier_event);
        if (sm_exception_breakpoint_pause_report_event)
            events_interface.FreeEvent(sm_exception_breakpoint_pause_report_event);
        if (sm_exception_breakpoint_int_report_event)
            events_interface.FreeEvent(sm_exception_breakpoint_int_report_event);
        syncpoint_manager.FreeSyncpoint(channel_syncpoint);
        throw;
    }
}

void nvhost_gpu::SignalNativeChannelFault(void* context) noexcept {
    auto* self = static_cast<nvhost_gpu*>(context);
    if (!self) return;
    const std::scoped_lock event_lock{self->native_error_event_mutex};
    if (!self->native_error_notifier_initialized || !self->error_notifier_event)
        return;
    try {
        self->error_notifier_event->Signal(self->system.Kernel());
    } catch (...) {
        // Fault delivery must never replace the already-latched GPU cause.
    }
}

nvhost_gpu::~nvhost_gpu() {
    if (channel_syncpoint == 0) return;
    // Normal guest close retires the channel from OnClose when its last FD
    // disappears. If teardown bypassed OnClose, preserve the same ordering
    // here while the ChannelState and NVDRV resources are still alive.
    if (!sessions.empty() && channel_state &&
        system.IsPoweredOn() && !system.IsShuttingDown()) {
        try {
            system.GPU().ReleaseChannel(*channel_state);
        } catch (...) {
#ifdef PS5_NATIVE
            // Destructors must not terminate the host if the GPU worker has
            // already failed. Preserve the fatal cause for the launcher while
            // continuing deterministic NVDRV resource destruction.
            ::Eden::RecordGpuFailure(std::current_exception());
#endif
        }
    }
    NativeGpuChannelRegistry::Instance().Unbind(channel_state.get());
    events_interface.FreeEvent(sm_exception_breakpoint_int_report_event);
    events_interface.FreeEvent(sm_exception_breakpoint_pause_report_event);
    events_interface.FreeEvent(error_notifier_event);
    syncpoint_manager.FreeSyncpoint(channel_syncpoint);
}

NvResult nvhost_gpu::Ioctl1(DeviceFD fd, Ioctl command, std::span<const u8> input,
                            std::span<u8> output) {
    if (UsesNativeAbi(fd) && !NativeEpochCurrent(fd))
        return NvResult::InvalidState;
    switch (command.group) {
    case 0x0:
        switch (command.cmd) {
        case 0x3:
            return WrapFixed(this, &nvhost_gpu::GetWaitbase, input, output);
        case 0x4: // NVHOST_IOCTL_CHANNEL_GET_MODMUTEX
            if (command.raw != 0xC0080004U) break;
            // not implemented yet on Encore: no real GPU module-mutex owner.
            return NvResult::NotImplemented;
        case 0x7: // NVHOST_IOCTL_CHANNEL_SET_SUBMIT_TIMEOUT
            if (command.raw != 0x40040007U) break;
            // not implemented yet on Encore: do not promise a scheduler timeout.
            return NvResult::NotImplemented;
        case 0x23: // NVHOST_IOCTL_CHANNEL_GET_CLK_RATE
            if (command.raw != 0xC0080023U) break;
            // not implemented yet on Encore: no native guest GPU clock source.
            return NvResult::NotImplemented;
        default:
            break;
        }
        break;
    case 'H':
        switch (command.cmd) {
        case 0x1:
            return WrapFixed(this, &nvhost_gpu::SetNVMAPfd, input, output);
        case 0x3:
            return WrapFixed(this, &nvhost_gpu::ChannelSetTimeout, input, output);
        case 0x8: {
#ifdef PS5_NATIVE
            unsigned ticket{};
            if (NextDetailedGpfifoTrace(g_gpfifo_route_trace, ticket))
                std::fprintf(stderr,
                             "EDEN_NS2_GPFIFO_ROUTE ticket=%u route=ioctl1-submit input=%zu output=%zu\n",
                             ticket, input.size(), output.size());
#endif
            return WrapFixedVariable<GpfifoInlineEntries>(
                this, &nvhost_gpu::SubmitGPFIFOBase1, input, output, fd, false);
        }
        case 0x19: { // NVGPU_IOCTL_CHANNEL_SUBMIT_GPFIFO_RETRY
            // SwitchBrew: identical IPC and fence contract to H:0x08.
            // Size in the ioctl opcode is variable; check direction/group/ID
            // while leaving actual payload bounds to WrapFixedVariable.
            if ((command.raw & 0xC000FFFFU) != 0xC0004819U) break;
            return WrapFixedVariable<GpfifoInlineEntries>(
                this, &nvhost_gpu::SubmitGPFIFOBase1, input, output, fd, false);
        }
        case 0x9:
            return WrapFixed(this, &nvhost_gpu::AllocateObjectContext, input, output, fd);
        case 0xb:
            return WrapFixed(this, &nvhost_gpu::ZCullBind, input, output);
        case 0xc:
            return WrapFixed(this, &nvhost_gpu::SetErrorNotifier, input, output, fd);
        case 0xd:
            return WrapFixed(this, &nvhost_gpu::SetChannelPriority, input, output);
        case 0xe: // NVGPU_IOCTL_CHANNEL_ENABLE
            if (command.raw != 0x0000480EU) break;
            if (!input.empty() || !output.empty()) return NvResult::InvalidSize;
            return NativeChannelSetEnabled(fd, true);
        case 0xf: // NVGPU_IOCTL_CHANNEL_DISABLE
            if (command.raw != 0x0000480FU) break;
            if (!input.empty() || !output.empty()) return NvResult::InvalidSize;
            return NativeChannelSetEnabled(fd, false);
        case 0x10: // NVGPU_IOCTL_CHANNEL_PREEMPT
            if (command.raw != 0x00004810U) break;
            // not implemented yet on Encore: requires a real GPU preemption boundary.
            return NvResult::NotImplemented;
        case 0x11: // NVGPU_IOCTL_CHANNEL_FORCE_RESET
            if (command.raw != 0x00004811U) break;
            // not implemented yet on Encore: requires real queued-work cancellation/reset.
            return NvResult::NotImplemented;
        case 0x13: // NVGPU_IOCTL_CHANNEL_CYCLE_STATS_SNAPSHOT
            if (command.raw != 0xC0104813U) break;
            // not implemented yet on Encore: no real GPU cycle-statistics snapshot.
            return NvResult::NotImplemented;
        case 0x12: { // Switch 2 NVGPU_IOCTL_CHANNEL_EVENT_ID_CONTROL
            if (command.raw != 0x40104812U) break;
            if (input.size() != sizeof(IoctlNativeEventIdControl) || !output.empty())
                return NvResult::InvalidSize;
            if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;
            return WrapFixed(this, &nvhost_gpu::NativeEventIdControl, input, output, fd);
        }
        case 0x16: { // Switch NVGPU_IOCTL_CHANNEL_GET_ERROR_INFO
            if (command.raw != 0x80804816U) break;
            if (!input.empty() || output.size() != sizeof(IoctlGetErrorInfo))
                return NvResult::InvalidSize;
            if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;
            return WrapFixed(this, &nvhost_gpu::GetErrorInfo, input, output, fd);
        }
        case 0x17: { // Switch NVGPU_IOCTL_CHANNEL_GET_ERROR_NOTIFICATION
            if (command.raw != 0xC0104817U) break;
            if (output.size() != sizeof(IoctlGetErrorNotification) ||
                (!input.empty() && input.size() != sizeof(IoctlGetErrorNotification)))
                return NvResult::InvalidSize;
            if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;
            return WrapFixed(this, &nvhost_gpu::GetErrorNotification, input, output, fd);
        }
        case 0x18:
            return WrapFixed(this, &nvhost_gpu::AllocGPFIFOEx, input, output, fd);
        case 0x1a:
            return WrapFixed(this, &nvhost_gpu::AllocGPFIFOEx2, input, output, fd);
        case 0x1b: {
#ifdef PS5_NATIVE
            unsigned ticket{};
            if (NextDetailedGpfifoTrace(g_gpfifo_route_trace, ticket))
                std::fprintf(stderr,
                             "EDEN_NS2_GPFIFO_ROUTE ticket=%u route=ioctl1-kickoff input=%zu output=%zu\n",
                             ticket, input.size(), output.size());
#endif
            return WrapFixedVariable<GpfifoInlineEntries>(
                this, &nvhost_gpu::SubmitGPFIFOBase1, input, output, fd, true);
        }
        case 0x1d:
            return WrapFixed(this, &nvhost_gpu::ChannelSetTimeslice, input, output);
        case 0x1e: { // Switch 2 NVGPU_IOCTL_CHANNEL_GET_USER_SYNCPOINT
            if (command.raw != 0xC010481EU) break;
            if (output.size() != sizeof(IoctlGetUserSyncpoint) ||
                (!input.empty() && input.size() != sizeof(IoctlGetUserSyncpoint)))
                return NvResult::InvalidSize;
            return WrapFixed(this, &nvhost_gpu::GetUserSyncpoint, input, output, fd);
        }
        case 0x1f: { // Switch 2 NVGPU_IOCTL_CHANNEL_SET_PREEMPTION_MODE
            // The guest provides two little-endian u32 preemption modes.
            // Encore's serialized GPU worker supports Wait-For-Idle only;
            // pretending to support mid-draw or mid-compute preemption
            // would make a later fence/scheduler guarantee untrue.
            if (command.raw != 0xC008481FU) break;
            if (input.size() != 8 || output.size() != 8)
                return NvResult::InvalidSize;
            const std::scoped_lock lock{channel_mutex};
            if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;
            u64 program_id{};
            if (const auto status = ValidateChannelOwner(fd, program_id);
                status != NvResult::Success)
                return status;
            std::array<u32_le, 2> modes{};
            std::memcpy(modes.data(), input.data(), sizeof(modes));
            // NVIDIA's common UAPI encodes graphics WFI as bit0, and
            // compute WFI/CTA as bit0/bit1. OunceVK's native 3D setup uses
            // {graphics=0, compute=2} before the first GPFIFO submission.
            // Persisting the requested scheduling mode is a real configuration
            // operation; it does NOT claim support for an explicit mid-job
            // PREEMPT ioctl, which remains fail-closed elsewhere.
            constexpr u32 NativeWfiBit = 1u;
            constexpr u32 NativeComputeCtaBit = 2u;
            const u32 graphics_mode = static_cast<u32>(modes[0]);
            const u32 compute_mode = static_cast<u32>(modes[1]);
            if ((graphics_mode & ~NativeWfiBit) != 0 ||
                (compute_mode & ~(NativeWfiBit | NativeComputeCtaBit)) != 0)
                return NvResult::NotImplemented;
            if (graphics_mode != 0)
                native_graphics_preemption_mode = graphics_mode;
            if (compute_mode != 0)
                native_compute_preemption_mode = compute_mode;
            std::memcpy(output.data(), modes.data(), sizeof(modes));
            return NvResult::Success;
        }
        case 0x20: // Switch 2 NVGPU_IOCTL_CHANNEL_OPEN
            if (command.raw != 0x40044820U) break;
            if (input.size() != sizeof(IoctlChannelOpen)) return NvResult::InvalidSize;
            return WrapFixed(this, &nvhost_gpu::ChannelOpen, input, output, fd);
        case 0x21: // Switch 2 NVGPU_IOCTL_CHANNEL_SETUP_BIND
            if (command.raw != 0xC0504821U) break;
            if (input.size() != sizeof(IoctlChannelSetupBind) ||
                output.size() != sizeof(IoctlChannelSetupBind))
                return NvResult::InvalidSize;
            return WrapFixed(this, &nvhost_gpu::ChannelSetupBind, input, output, fd);
        default:
            break;
        }
        break;
    case 'G':
        switch (command.cmd) {
        case 0x14:
            return WrapFixed(this, &nvhost_gpu::SetClientData, input, output);
        case 0x15:
            return WrapFixed(this, &nvhost_gpu::GetClientData, input, output);
        default:
            break;
        }
        break;
    }
    UNIMPLEMENTED_MSG("Unimplemented ioctl={:08X}", command.raw);
    return NvResult::NotImplemented;
};

NvResult nvhost_gpu::Ioctl2(DeviceFD fd, Ioctl command, std::span<const u8> input,
                            std::span<const u8> inline_input, std::span<u8> output) {
    if (UsesNativeAbi(fd) && !NativeEpochCurrent(fd))
        return NvResult::InvalidState;
    switch (command.group) {
    case 'H':
        switch (command.cmd) {
        case 0x1b: {
#ifdef PS5_NATIVE
            unsigned ticket{};
            if (NextDetailedGpfifoTrace(g_gpfifo_route_trace, ticket))
                std::fprintf(stderr,
                             "EDEN_NS2_GPFIFO_ROUTE ticket=%u route=ioctl2-kickoff input=%zu inline=%zu output=%zu\n",
                             ticket, input.size(), inline_input.size(), output.size());
#endif
            return WrapFixedInlIn<GpfifoInlineEntries>(
                this, &nvhost_gpu::SubmitGPFIFOBase2, input, inline_input,
                output, fd);
        }
        case 0x1c: { // NVGPU_IOCTL_CHANNEL_SUBMIT_GPFIFO2_RETRY
            // Same Ioctl2 inline entries and fence semantics as H:0x1b.
            // Keep the real FD-owner, GPFIFO, OOM and syncpoint checks in
            // SubmitGPFIFOBase2/SubmitGPFIFOImpl, never fake a retry fence.
            if (command.raw != 0xC018481CU) break;
            return WrapFixedInlIn<GpfifoInlineEntries>(
                this, &nvhost_gpu::SubmitGPFIFOBase2, input, inline_input,
                output, fd);
        }
        }
        break;
    }
    UNIMPLEMENTED_MSG("Unimplemented ioctl={:08X}", command.raw);
    return NvResult::NotImplemented;
}

NvResult nvhost_gpu::Ioctl3(DeviceFD fd, Ioctl command, std::span<const u8> input,
                            std::span<u8> output, std::span<u8> inline_output) {
    if (UsesNativeAbi(fd) && !NativeEpochCurrent(fd))
        return NvResult::InvalidState;
    UNIMPLEMENTED_MSG("Unimplemented ioctl={:08X}", command.raw);
    return NvResult::NotImplemented;
}

void nvhost_gpu::OnOpen(NvCore::SessionId session_id, DeviceFD fd) {
    const std::scoped_lock channel_lock{channel_mutex};
    const std::scoped_lock identity_lock{native_identity_mutex};
    sessions[fd] = session_id;
    // OunceVK normally opens /dev/nvhost-gpu after gsvOpenGpu/VM import.
    // Capture that exact process epoch now; a pre-GSV descriptor can still
    // perform the same one-way capture later in UsesNativeAbi().
    if (const auto* session = core.GetSession(session_id);
        session && session->process) {
        if (const auto ticket =
                NativeGpuProcessRegistry::Instance().CaptureTicket(session->process))
            native_generations.emplace(fd, ticket->generation);
    }
    // AllocateChannel publishes a GPU registry owner. Do this only after
    // Module has inserted the FD and all throwing session bookkeeping has
    // succeeded. If either allocation fails, no orphan channel can remain.
    // Reopening an existing shared device preserves its existing channel.
    if (!channel_state) {
        channel_state = system.GPU().AllocateChannel();
    }
}

void nvhost_gpu::OnClose(DeviceFD fd) {
    const std::scoped_lock lock{channel_mutex};
#ifdef PS5_NATIVE
    std::fprintf(stderr,
                 "EDEN_NS2_GPU_CLOSE fd=%d sessions_before=%zu enabled=%u gpfifo=%u tsg_claim=%d\n",
                 static_cast<int>(fd), sessions.size(), native_channel_enabled ? 1U : 0U,
                 native_gpfifo_configured ? 1U : 0U, native_tsg_binding ? 1 : 0);
#endif
    {
        const std::scoped_lock identity_lock{native_identity_mutex};
        native_generations.erase(fd);
        sessions.erase(fd);
    }
    pre_native_gpfifo_entries.erase(fd);
    if (native_tsg_binding && native_tsg_binding->channel_fd == fd)
        native_tsg_binding.reset();
    // One shared ChannelState backs every live /dev/nvhost-gpu descriptor.
    // Closing a 3D or copy FD must not disable the surviving channel. Reset
    // device-wide native state only when the final descriptor is gone.
    if (sessions.empty()) {
        native_channel_enabled = false;
        native_gpfifo_configured = false;
        native_runlist_id.reset();
        native_tsg_binding.reset();
        pre_native_gpfifo_entries.clear();
    }
    // Once the final FD closes, release Maxwell/NS1 (and native NS2) state
    // before a later title can allocate another channel in this PS5 process.
    if (sessions.empty() && channel_state &&
        system.IsPoweredOn() && !system.IsShuttingDown()) {
        try {
            system.GPU().ReleaseChannel(*channel_state);
        } catch (...) {
#ifdef PS5_NATIVE
            // Module::Close erases the FD only after OnClose returns. Do not
            // strand the device when a failed GPU worker makes the sync wait
            // throw; latch the failure and let the normal erase/destructor run.
            ::Eden::RecordGpuFailure(std::current_exception());
#endif
        }
    }
}

bool nvhost_gpu::CanBindNativeTsgChannel(DeviceFD fd, NvCore::SessionId owner, DeviceFD tsg_fd) {
    const std::scoped_lock lk{channel_mutex};
    const auto it = sessions.find(fd);
    if (it == sessions.end()) return false;
    const auto* channel = core.GetSession(it->second);
    const auto* tsg = core.GetSession(owner);
    return channel && tsg && channel->process &&
           channel->process == tsg->process &&
           UsesNativeAbi(fd) && NativeEpochCurrent(fd) &&
           (!native_tsg_binding ||
            (native_tsg_binding->channel_fd == fd &&
             native_tsg_binding->session.id == owner.id &&
             native_tsg_binding->tsg_fd == tsg_fd));
}

bool nvhost_gpu::TryClaimNativeTsgChannel(DeviceFD fd, NvCore::SessionId owner, DeviceFD tsg_fd) {
    const std::scoped_lock lock{channel_mutex};
    const auto it = sessions.find(fd);
    if (it == sessions.end() || !channel_state) {
#ifdef PS5_NATIVE
        std::fprintf(stderr, "EDEN_NS2_TSG_CLAIM fd=%d tsg_fd=%d ok=0 reason=no_channel\n",
                     static_cast<int>(fd), static_cast<int>(tsg_fd));
#endif
        return false;
    }
    const auto* channel = core.GetSession(it->second);
    const auto* tsg = core.GetSession(owner);
    if (!channel || !tsg || !channel->process ||
        channel->process != tsg->process ||
        !UsesNativeAbi(fd) || !NativeEpochCurrent(fd) ||
        (native_tsg_binding &&
         (native_tsg_binding->channel_fd != fd ||
          native_tsg_binding->session.id != owner.id ||
          native_tsg_binding->tsg_fd != tsg_fd))) {
#ifdef PS5_NATIVE
        std::fprintf(stderr,
                     "EDEN_NS2_TSG_CLAIM fd=%d tsg_fd=%d ok=0 reason=denied chan=%d tsg=%d "
                     "same_proc=%d native=%d epoch=%d held=%d\n",
                     static_cast<int>(fd), static_cast<int>(tsg_fd), channel ? 1 : 0,
                     tsg ? 1 : 0, (channel && tsg && channel->process &&
                                   channel->process == tsg->process) ? 1 : 0,
                     UsesNativeAbi(fd) ? 1 : 0, NativeEpochCurrent(fd) ? 1 : 0,
                     native_tsg_binding ? 1 : 0);
#endif
        return false;
    }
    native_tsg_binding = NativeTsgClaim{fd, owner, tsg_fd};
#ifdef PS5_NATIVE
    std::fprintf(stderr, "EDEN_NS2_TSG_CLAIM fd=%d tsg_fd=%d ok=1\n",
                 static_cast<int>(fd), static_cast<int>(tsg_fd));
#endif
    return true;
}

void nvhost_gpu::ReleaseNativeTsgChannel(DeviceFD fd, NvCore::SessionId owner, DeviceFD tsg_fd) {
    const std::scoped_lock lock{channel_mutex};
    if (native_tsg_binding && native_tsg_binding->channel_fd == fd &&
        native_tsg_binding->session.id == owner.id &&
        native_tsg_binding->tsg_fd == tsg_fd) {
        // OnClose must revoke submission even if group DISABLE failed because
        // its TSG session or channel epoch has already been torn down.
        // Match the exact TSG claim before touching shared GPU channel state.
        native_channel_enabled = false;
        native_tsg_binding.reset();
#ifdef PS5_NATIVE
        std::fprintf(stderr, "EDEN_NS2_TSG_RELEASE fd=%d tsg_fd=%d matched=1\n",
                     static_cast<int>(fd), static_cast<int>(tsg_fd));
#endif
    }
}

NvResult nvhost_gpu::SetNativeTsgChannelEnabled(DeviceFD fd, NvCore::SessionId owner,
                                                DeviceFD tsg_fd, bool enabled) {
    const std::scoped_lock lock{channel_mutex};
    const auto it = sessions.find(fd);
    if (it == sessions.end()) return NvResult::InvalidState;
    const auto* channel = core.GetSession(it->second);
    const auto* tsg = core.GetSession(owner);
    if (!channel || !tsg || !channel->process ||
        channel->process != tsg->process ||
        !UsesNativeAbi(fd) || !NativeEpochCurrent(fd) ||
        !channel_state || !native_tsg_binding ||
        native_tsg_binding->channel_fd != fd ||
        native_tsg_binding->session.id != owner.id ||
        native_tsg_binding->tsg_fd != tsg_fd)
        return NvResult::InvalidState;
    // If this FD was configured before GSV publication, preserve that real
    // allocation while honoring this explicit enable/disable request.
    (void)AdoptPreNativeGpfifo(fd);
    native_channel_enabled = enabled;
    return NvResult::Success;
}

NvResult nvhost_gpu::NativeChannelSetEnabled(DeviceFD fd, bool enabled) {
    const std::scoped_lock lock{channel_mutex};
    if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;
    u64 program_id{};
    if (const auto status = ValidateChannelOwner(fd, program_id);
        status != NvResult::Success)
        return status;
    if (!channel_state) return NvResult::InvalidState;
    // An explicit native scheduling command consumes any pre-GSV allocation
    // proof before changing enabled state. A later submit may not silently
    // undo an explicit disable.
    (void)AdoptPreNativeGpfifo(fd);
    native_channel_enabled = enabled;
    return NvResult::Success;
}

NvResult nvhost_gpu::ChannelOpen(IoctlChannelOpen& params, DeviceFD fd) {
    // This ioctl selects an engine runlist for the *existing*, live
    // scheduler channel. The two advertised runlists are graphics (0)
    // and asynchronous copy (1). Creating the GPFIFO ring and USERD
    // still belongs to CHANNEL_SETUP_BIND, never to this method.
    const std::scoped_lock lock{channel_mutex};
    if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;
    u64 program_id{};
    if (const auto status = ValidateChannelOwner(fd, program_id);
        status != NvResult::Success)
        return status;
    const s32 runlist_id = static_cast<s32>(params.runlist_id);
    if (runlist_id != 0 && runlist_id != 1) return NvResult::BadParameter;
    if (!channel_state) return NvResult::InvalidState;
    if (native_runlist_id)
        return *native_runlist_id == runlist_id
            ? NvResult::Success : NvResult::AlreadyAllocated;
    if (channel_state->initialized) return NvResult::InvalidState;
    // No fake host GPU runlist, memory mapping, syncpoint or fence:
    // the existing virtual GPU queue already owns this ChannelState.
    channel_state->program_id = program_id;
    native_runlist_id = runlist_id;
    return NvResult::Success;
}

NvResult nvhost_gpu::ChannelSetupBind(IoctlChannelSetupBind& params, DeviceFD fd) {
    // Run the strict ABI/feature admission BEFORE touching the GPU queue,
    // NVMap backing, process registry, or future synchronization state.
    for (const auto reserved : params.reserved)
        if (static_cast<u32>(reserved) != 0) return NvResult::BadParameter;
    const NativeKernelChannelSetupRequest request{
        static_cast<u32>(params.num_gpfifo_entries),
        static_cast<u32>(params.num_inflight_jobs),
        static_cast<u32>(params.flags),
        static_cast<s32>(params.userd_dmabuf_fd),
        static_cast<s32>(params.gpfifo_dmabuf_fd),
        static_cast<u64>(params.userd_dmabuf_offset),
        static_cast<u64>(params.gpfifo_dmabuf_offset)};
    const auto admission = ValidateNativeKernelChannelSetup(request);
    if (admission == NativeKernelChannelSetupStatus::Invalid)
        return NvResult::BadParameter;
    if (admission != NativeKernelChannelSetupStatus::Valid)
        return NvResult::NotImplemented;

    const std::scoped_lock lock{channel_mutex};
    if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;
    u64 program_id{};
    if (const auto status = ValidateChannelOwner(fd, program_id);
        status != NvResult::Success)
        return status;
    // CHANNEL_OPEN selected the authenticated logical runlist. A real GMMU
    // must already be bound via nvhost-as-gpu before creating GPU state.
    if (!channel_state || !channel_state->memory_manager ||
        !native_runlist_id.has_value())
        return NvResult::InvalidState;
    if (channel_state->initialized) return NvResult::AlreadyAllocated;

    // Kernel mode hands command lists to the existing software GPU queue,
    // exactly as AllocGPFIFOEx2 does. No fake USERD/GPFIFO guest allocation
    // and no doorbell token are returned. User mode was rejected above.
    channel_state->program_id = program_id;
    system.GPU().InitChannel(*channel_state, program_id);
    if (!channel_state->initialized || channel_state->bind_id < 0)
        return NvResult::InvalidState;

    // CHANNEL_SETUP_BIND ends with the native channel bound to its runlist.
    // Unlike CHANNEL_OPEN, this successful bind makes GPFIFO work runnable;
    // otherwise the first kernel-mode H:0x1B submit is rejected as disabled.
    // Publish only after InitChannel succeeds, never on a failed setup.
    pre_native_gpfifo_entries.erase(fd);
    native_channel_enabled = true;
    native_gpfifo_configured = true;

    // Switch 2 returns the complete setup-bind response. Kernel submit has no
    // guest USERD/GPFIFO/usermode-MMIO mappings, so those addresses and the
    // doorbell token remain zero. The virtual GPU scheduler's bind_id is the
    // emulated channel id corresponding to nvgpu's chid.
    params.work_submit_token = 0;
    params.gpfifo_gpu_va = 0;
    params.userd_gpu_va = 0;
    params.usermode_mmio_gpu_va = 0;
    params.hw_channel_id = static_cast<u32>(channel_state->bind_id);
    return NvResult::Success;
}

NvResult nvhost_gpu::GetUserSyncpoint(IoctlGetUserSyncpoint& params, DeviceFD fd) {
    const std::scoped_lock lock{channel_mutex};
    if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;
    u64 program_id{};
    if (const auto status = ValidateChannelOwner(fd, program_id);
        status != NvResult::Success)
        return status;
    if (!channel_state || !channel_state->memory_manager ||
        channel_syncpoint == 0 ||
        channel_syncpoint >= Tegra::MemoryManager::NumShimSyncpoints ||
        !syncpoint_manager.IsSyncpointAllocated(channel_syncpoint))
        return NvResult::InvalidState;

    // The AS ioctl A:0xB must have already installed a real, readable
    // syncpoint shim in the exact GMMU bound to this channel. Never return
    // an invented GPU VA: NVN subsequently dereferences this address.
    const GPUVAddr shim = channel_state->memory_manager->GetNativeSyncpointShim();
    const u64 stride = channel_state->memory_manager->GetNativeSyncpointShimStride();
    if (!shim || shim > std::numeric_limits<GPUVAddr>::max() -
                             u64{channel_syncpoint} * stride)
        return NvResult::InvalidState;
    // NVIDIA's nvgpu_channel_get_user_syncpoint returns the CURRENT
    // Host1x syncpoint read (syncpt_read_ext_check), not the projected
    // counter_max of GetSyncpointFence(). That future fence value could
    // make an NVN user channel wait for a GPU job it has not submitted.
    // Match the very same guest-visible atomic word that GPU reads from
    // the shim address returned below.
    const u32 current = system.Host1x().GetSyncpointManager()
                            .GetGuestSyncpointValue(channel_syncpoint);
    params.gpu_va = shim + u64{channel_syncpoint} * stride;
    params.syncpoint_id = channel_syncpoint;
    params.syncpoint_max = current;
    return NvResult::Success;
}

NvResult nvhost_gpu::SetNVMAPfd(IoctlSetNvmapFD& params) {
    LOG_DEBUG(Service_NVDRV, "called, fd={}", params.nvmap_fd);

    nvmap_fd = params.nvmap_fd;
    return NvResult::Success;
}

NvResult nvhost_gpu::SetClientData(IoctlClientData& params) {
    LOG_DEBUG(Service_NVDRV, "called");
    user_data = params.data;
    return NvResult::Success;
}

NvResult nvhost_gpu::GetClientData(IoctlClientData& params) {
    LOG_DEBUG(Service_NVDRV, "called");
    params.data = user_data;
    return NvResult::Success;
}

NvResult nvhost_gpu::ZCullBind(IoctlZCullBind& params) {
    zcull_params = params;
    LOG_DEBUG(Service_NVDRV, "called, gpu_va={:X}, mode={:X}", zcull_params.gpu_va,
              zcull_params.mode);
    return NvResult::Success;
}

NvResult nvhost_gpu::NativeEventIdControl(IoctlNativeEventIdControl& params, DeviceFD fd) {
    // Ounce's S2 channel wrapper serializes {cmd, event_id, u64 zero} into
    // 0x40104812. Nintendo documents these ids as the same ones returned by
    // QueryEvent. SwitchBrew exposes exactly ids 1..3 for /dev/nvhost-gpu:
    // breakpoint-int, breakpoint-pause and error-notifier. Keep undocumented
    // native QueryEvent extensions outside this ioctl contract.
    const std::scoped_lock lock{channel_mutex};
    if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;

    u64 program_id{};
    if (const auto status = ValidateChannelOwner(fd, program_id);
        status != NvResult::Success)
        return status;

    const u32 cmd = static_cast<u32>(params.cmd);
    const u32 event_id = static_cast<u32>(params.id);
    if (cmd > 2 || event_id == 0 || event_id > 3)
        return NvResult::BadParameter;
    if (static_cast<u64>(params.reserved) != 0)
        return NvResult::NotImplemented;

    Kernel::KEvent* event{};
    switch (event_id) {
    case 1:
        event = sm_exception_breakpoint_int_report_event;
        break;
    case 2:
        event = sm_exception_breakpoint_pause_report_event;
        break;
    case 3:
        event = error_notifier_event;
        break;
    default:
        // Rejected by the public QueryEvent-id bound above.
        return NvResult::BadParameter;
    }

    const u32 bit = 1u << event_id;
    std::unique_lock<std::mutex> error_event_lock{native_error_event_mutex, std::defer_lock};
    if (event_id == 3) error_event_lock.lock();
    switch (cmd) {
    case 0: // disable
        native_event_enable_mask &= ~bit;
        event->GetReadableEvent().Clear(system.Kernel());
        break;
    case 1: // enable
        native_event_enable_mask |= bit;
        // Registration starts from a clean event state. Actual GPU fault/
        // breakpoint producers can signal the already-exported QueryEvent.
        event->GetReadableEvent().Clear(system.Kernel());
#ifdef PS5_NATIVE
        if (event_id == 3 && native_error_notifier_initialized && ::Eden::PeekGpuFailure())
            event->Signal(system.Kernel());
#endif
        break;
    case 2: // clear
        event->GetReadableEvent().Clear(system.Kernel());
        break;
    }
    return NvResult::Success;
}

NvResult nvhost_gpu::SetErrorNotifier(IoctlSetErrorNotifier& params, DeviceFD fd) {
    // Nintendo intentionally removed Linux nvgpu's userspace notifier DMA.
    // offset/size are ignored; mem is only a non-zero enable token. Error
    // details are read through H:0x16/H:0x17.
    if (!UsesNativeAbi(fd)) {
        LOG_WARNING(Service_NVDRV, "(STUBBED) called, offset={:X}, size={:X}, mem={:X}",
                    params.offset, params.size, params.mem);
        return NvResult::Success;
    }

    const std::scoped_lock lock{channel_mutex};
    u64 program_id{};
    if (const auto status = ValidateChannelOwner(fd, program_id);
        status != NvResult::Success)
        return status;

    const std::scoped_lock event_lock{native_error_event_mutex};
    native_error_notifier_initialized = static_cast<u32>(params.mem) != 0;
    native_error_info = {};
    // OunceVK reads H:0x17 immediately after installing the notifier and
    // requires status==0 for a healthy channel. Zero-initialize the snapshot;
    // future real GPU faults may replace it with a non-zero status.
    native_error_notification = {};
    error_notifier_event->GetReadableEvent().Clear(system.Kernel());
#ifdef PS5_NATIVE
    if (native_error_notifier_initialized && ::Eden::PeekGpuFailure())
        error_notifier_event->Signal(system.Kernel());
#endif
    return NvResult::Success;
}

NvResult nvhost_gpu::GetErrorInfo(IoctlGetErrorInfo& params, DeviceFD fd) {
    const std::scoped_lock lock{channel_mutex};
    if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;
    u64 program_id{};
    if (const auto status = ValidateChannelOwner(fd, program_id);
        status != NvResult::Success)
        return status;
    if (!native_error_notifier_initialized)
        return NvResult::InvalidState;

    params = native_error_info;
    return NvResult::Success;
}

NvResult nvhost_gpu::GetErrorNotification(IoctlGetErrorNotification& params, DeviceFD fd) {
    const std::scoped_lock lock{channel_mutex};
    if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;
    u64 program_id{};
    if (const auto status = ValidateChannelOwner(fd, program_id);
        status != NvResult::Success)
        return status;
    if (!native_error_notifier_initialized)
        return NvResult::InvalidState;

    // OunceVK's native completion path reads H:0x17 directly after the
    // producer counter/marker join and treats any non-zero status as fatal.
    // Encore's GPU failure latch is title-wide: once the GPU worker/backend
    // has failed, no channel can make further progress. NVIDIA's robust
    // channel notifier defines 0xFFFF as the generic ERROR status. Do not
    // invent an info32 firmware error type until a channel-specific cause is
    // available; report only the proven health bit and keep the snapshot
    // latched until SetErrorNotifier resets it or the title is destroyed.
#ifdef PS5_NATIVE
    if (::Eden::PeekGpuFailure() &&
        static_cast<u16>(native_error_notification.status) == 0) {
        constexpr u16 RobustChannelErrorStatus = 0xFFFF;
        native_error_notification.status = RobustChannelErrorStatus;
        SignalNativeChannelFault(this);
    }
#endif
    params = native_error_notification;
    return NvResult::Success;
}
NvResult nvhost_gpu::SetChannelPriority(IoctlChannelSetPriority& params) {
    channel_priority = params.priority;
    LOG_INFO(Service_NVDRV, "called, priority={:X}", channel_priority);

    switch (static_cast<ChannelPriority>(channel_priority)) {
    case ChannelPriority::Low: channel_timeslice = 1300; break;
    case ChannelPriority::Medium: channel_timeslice = 2600; break;
    case ChannelPriority::High: channel_timeslice = 5200; break;
    default : return NvResult::BadParameter;
    }

    return NvResult::Success;
}

NvResult nvhost_gpu::ValidateChannelOwner(DeviceFD fd, u64& program_id) {
    // Never index the session map: a malformed FD creates a ghost entry, and a
    // null GetSession/process could dereference during GPFIFO allocation.
    const auto it = sessions.find(fd);
    if (it == sessions.end()) return NvResult::InvalidState;
    const auto* session = core.GetSession(it->second);
    if (!session || !session->process) return NvResult::InvalidState;
    const auto* process = session->process;

    // Unlike a legacy Maxwell channel, a native Ampere channel may not be
    // initialised by a foreign FD that shares the same NVDRV device object.
    // Match the real per-FD owner BEFORE InitChannel, program_id or ctxObjs
    // are changed, not only at the later SubmitGPFIFOImpl boundary.
    const bool native = UsesNativeAbi(fd);
    if (native && !NativeEpochCurrent(fd))
        return NvResult::InvalidState;
    for (const auto& opened_fd : sessions) {
        const auto* opened = core.GetSession(opened_fd.second);
        if (native) {
            if (!opened || opened->process != process ||
                !UsesNativeAbi(opened_fd.first) ||
                !NativeEpochCurrent(opened_fd.first))
                return NvResult::InvalidState;
        } else if (UsesNativeAbi(opened_fd.first)) {
            // A legacy FD cannot initialise a device with any native owner.
            // Mixed legacy/legacy FDs keep their original compatibility.
            return NvResult::InvalidState;
        }
    }
    program_id = process->GetProgramId();
    return NvResult::Success;
}

NvResult nvhost_gpu::AllocGPFIFOEx(IoctlAllocGpfifoEx& params, DeviceFD fd) {
    LOG_DEBUG(Service_NVDRV, "called, num_entries={:X}, flags={:X}, reserved1={:X}, "
              "reserved2={:X}, reserved3={:X}",
              params.num_entries, params.flags, params.reserved[0], params.reserved[1],
              params.reserved[2]);

    std::scoped_lock lk(channel_mutex);
    u64 program_id{};
    if (const auto status = ValidateChannelOwner(fd, program_id);
        status != NvResult::Success)
        return status;
    const bool native = UsesNativeAbi(fd);
    // Unlike S2 SETUP_BIND the legacy ring size need not be a power of two,
    // but a zero/overflowed native ring is not an allocation. Reject before
    // publishing the logical GPFIFO enable state or initializing the GPU.
    if (native &&
        !ValidNativeGpfifoLegacyAllocationCount(
            static_cast<u32>(params.num_entries)))
        return NvResult::BadParameter;
    if (channel_state->initialized) {
        LOG_DEBUG(Service_NVDRV, "Channel already initialized; AllocGPFIFOEx returning AlreadyAllocated");
        return NvResult::AlreadyAllocated;
    }

    // Store program id for later lazy initialization
    channel_state->program_id = program_id;

    // If address space is not yet bound, defer channel initialization.
    if (!channel_state->memory_manager) {
        // This allocation succeeded before AS BindChannel installed the
        // GMMU. Publish the native channel's logical enabled state now:
        // otherwise its later first submit is rejected as disabled before
        // SubmitGPFIFOImpl can perform the deferred InitChannel. The submit
        // still requires a real bound GMMU and initialized scheduler.
        if (native) {
            pre_native_gpfifo_entries.erase(fd);
            native_channel_enabled = true;
            native_gpfifo_configured = true;
        } else {
            pre_native_gpfifo_entries.insert_or_assign(
                fd, static_cast<u32>(params.num_entries));
        }
        params.fence_out = syncpoint_manager.GetSyncpointFence(channel_syncpoint);
        return NvResult::Success;
    }

    system.GPU().InitChannel(*channel_state, program_id);
    // NVIDIA Ampere channel_setup_bind ends with ga10b_channel_bind(),
    // which enables the channel. A native allocation cannot succeed until
    // InitChannel really publishes a scheduler channel and valid bind id.
    if (native) {
        if (!channel_state->initialized || channel_state->bind_id < 0)
            return NvResult::InvalidState;
        pre_native_gpfifo_entries.erase(fd);
        native_channel_enabled = true;
        native_gpfifo_configured = true;
    } else {
        pre_native_gpfifo_entries.insert_or_assign(
            fd, static_cast<u32>(params.num_entries));
    }

    params.fence_out = syncpoint_manager.GetSyncpointFence(channel_syncpoint);

    return NvResult::Success;
}

NvResult nvhost_gpu::AllocGPFIFOEx2(IoctlAllocGpfifoEx& params, DeviceFD fd) {
    LOG_DEBUG(Service_NVDRV,
              "called, num_entries={:X}, flags={:X}, reserved1={:X}, "
              "reserved2={:X}, reserved3={:X}",
              params.num_entries, params.flags, params.reserved[0], params.reserved[1],
              params.reserved[2]);

    std::scoped_lock lk(channel_mutex);
    u64 program_id{};
    if (const auto status = ValidateChannelOwner(fd, program_id);
        status != NvResult::Success)
        return status;
    const bool native = UsesNativeAbi(fd);
    // Unlike S2 SETUP_BIND the legacy ring size need not be a power of two,
    // but a zero/overflowed native ring is not an allocation. Reject before
    // publishing the logical GPFIFO enable state or initializing the GPU.
    if (native &&
        !ValidNativeGpfifoLegacyAllocationCount(
            static_cast<u32>(params.num_entries)))
        return NvResult::BadParameter;
    if (channel_state->initialized) {
        LOG_DEBUG(Service_NVDRV, "Channel already initialized; AllocGPFIFOEx2 returning AlreadyAllocated");
        return NvResult::AlreadyAllocated;
    }

    // Store program id for later lazy initialization
    channel_state->program_id = program_id;

    // If address space is not yet bound, defer channel initialization.
    if (!channel_state->memory_manager) {
        // This allocation succeeded before AS BindChannel installed the
        // GMMU. Publish the native channel's logical enabled state now:
        // otherwise its later first submit is rejected as disabled before
        // SubmitGPFIFOImpl can perform the deferred InitChannel. The submit
        // still requires a real bound GMMU and initialized scheduler.
        if (native) {
            pre_native_gpfifo_entries.erase(fd);
            native_channel_enabled = true;
            native_gpfifo_configured = true;
        } else {
            pre_native_gpfifo_entries.insert_or_assign(
                fd, static_cast<u32>(params.num_entries));
        }
        params.fence_out = syncpoint_manager.GetSyncpointFence(channel_syncpoint);
        return NvResult::Success;
    }

    system.GPU().InitChannel(*channel_state, program_id);
    // NVIDIA Ampere channel_setup_bind ends with ga10b_channel_bind(),
    // which enables the channel. A native allocation cannot succeed until
    // InitChannel really publishes a scheduler channel and valid bind id.
    if (native) {
        if (!channel_state->initialized || channel_state->bind_id < 0)
            return NvResult::InvalidState;
        pre_native_gpfifo_entries.erase(fd);
        native_channel_enabled = true;
        native_gpfifo_configured = true;
    } else {
        pre_native_gpfifo_entries.insert_or_assign(
            fd, static_cast<u32>(params.num_entries));
    }

    params.fence_out = syncpoint_manager.GetSyncpointFence(channel_syncpoint);

    return NvResult::Success;
}

s32_le nvhost_gpu::GetObjectContextClassNumberIndex(CtxClasses class_number) {
    constexpr s32_le invalid_class_number_index = -1;
    switch (class_number) {
    case CtxClasses::Ctx2D: return 0;
    case CtxClasses::Ctx3D: return 1;
    case CtxClasses::CtxCompute: return 2;
    case CtxClasses::CtxKepler: return 3;
    case CtxClasses::CtxDMA: return 4;
    case CtxClasses::CtxChannelGPFIFO: return 5;
    default: return invalid_class_number_index;
    }
}

NvResult nvhost_gpu::AllocateObjectContext(IoctlAllocObjCtx& params, DeviceFD fd) {
    LOG_DEBUG(Service_NVDRV, "called, class_num={:#x}, flags={:#x}, obj_id={:#x}", params.class_num,
              params.flags, params.obj_id);

    // Do not require channel initialization here: some clients allocate contexts before binding.
    if (!channel_state) {
        LOG_ERROR(Service_NVDRV, "No channel state available!");
        return NvResult::InvalidState;
    }

    std::scoped_lock lk(channel_mutex);
    u64 verified_program_id{};
    if (const auto status = ValidateChannelOwner(fd, verified_program_id);
        status != NvResult::Success)
        return status;

    if (params.flags) {
        LOG_WARNING(Service_NVDRV, "non-zero flags={:#x} for class={:#x}", params.flags,
                    params.class_num);

        constexpr u32 allowed_mask{};
        params.flags = allowed_mask;
    }

    s32_le ctx_class_number_index = 
        GetObjectContextClassNumberIndex(static_cast<CtxClasses>(params.class_num));
    if (UsesNativeAbi(fd)) {
        if (const auto slot = GetNativeGpuContextSlot(params.class_num))
            ctx_class_number_index = static_cast<s32_le>(*slot);
    }
    if (ctx_class_number_index < 0) {
        LOG_ERROR(Service_NVDRV, "Invalid class number for object context: {:#x}",
                  params.class_num);
        return NvResult::BadParameter;
    }

    if (ctxObjs[ctx_class_number_index].has_value()) {
        LOG_WARNING(Service_NVDRV, "Object context for class {:#x} already allocated on this channel",
                    params.class_num);
        return NvResult::AlreadyAllocated;
    }

    // Defer actual hardware context binding until channel is initialized.
    ctxObjs[ctx_class_number_index] = params;

    return NvResult::Success;
}

static boost::container::small_vector<Tegra::CommandHeader, 512> BuildWaitCommandList(
    NvFence fence) {
    return {
        Tegra::BuildCommandHeader(Tegra::BufferMethods::SyncpointPayload, 1,
                                  Tegra::SubmissionMode::Increasing),
        {fence.value},
        Tegra::BuildCommandHeader(Tegra::BufferMethods::SyncpointOperation, 1,
                                  Tegra::SubmissionMode::Increasing),
        BuildFenceAction(Tegra::Engines::Puller::FenceOperation::Acquire, fence.id),
    };
}

static boost::container::small_vector<Tegra::CommandHeader, 512> BuildIncrementCommandList(
    NvFence fence, u32 count = 2) {
    boost::container::small_vector<Tegra::CommandHeader, 512> result{
        Tegra::BuildCommandHeader(Tegra::BufferMethods::SyncpointPayload, 1,
                                  Tegra::SubmissionMode::Increasing),
        {}};

    for (u32 index = 0; index < count; ++index) {
        result.push_back(Tegra::BuildCommandHeader(Tegra::BufferMethods::SyncpointOperation, 1,
                                                   Tegra::SubmissionMode::Increasing));
        result.push_back(
            BuildFenceAction(Tegra::Engines::Puller::FenceOperation::Increment, fence.id));
    }

    return result;
}

static boost::container::small_vector<Tegra::CommandHeader, 512> BuildIncrementWithWfiCommandList(
    NvFence fence, u32 count = 2) {
    boost::container::small_vector<Tegra::CommandHeader, 512> result{
        Tegra::BuildCommandHeader(Tegra::BufferMethods::WaitForIdle, 1,
                                  Tegra::SubmissionMode::Increasing),
        {}};
    auto increment_list{BuildIncrementCommandList(fence, count)};
    result.insert(result.end(), increment_list.begin(), increment_list.end());
    return result;
}

NvResult nvhost_gpu::SubmitGPFIFOImpl(IoctlSubmitGpfifo& params, Tegra::CommandList&& entries, DeviceFD fd) {
    LOG_TRACE(Service_NVDRV, "called, gpfifo={:X}, num_entries={:X}, flags={:X}", params.address,
              params.num_entries, params.flags.raw);

    auto& gpu = system.GPU();

    std::scoped_lock lock(channel_mutex);

    // Reject malformed native submits BEFORE InitChannel, GPU channel
    // registry mutations or syncpoint reservations. Invalid guest flags
    // used to initialise a channel and bind an owner despite returning
    // BadParameter later. Maxwell/NS1 retains its original admission.
    const bool native = UsesNativeAbi(fd);
    auto& flags = params.flags;
#ifdef PS5_NATIVE
    unsigned impl_trace_ticket{};
    const bool trace_impl = NextDetailedGpfifoTrace(g_gpfifo_impl_trace, impl_trace_ticket);
    if (trace_impl)
        std::fprintf(stderr,
                     "EDEN_NS2_GPFIFO_IMPL ticket=%u stage=enter native=%u initialized=%u gmmu=%u entries=%u flags=%08x fence_id=%u fence_value=%u\n",
                     impl_trace_ticket, static_cast<unsigned>(native),
                     static_cast<unsigned>(channel_state->initialized),
                     static_cast<unsigned>(channel_state->memory_manager != nullptr),
                     static_cast<unsigned>(params.num_entries),
                     static_cast<unsigned>(flags.raw),
                     static_cast<unsigned>(params.fence.id),
                     static_cast<unsigned>(params.fence.value));
#endif
    const auto native_plan = native
        ? PlanNativeSubmission(static_cast<u32>(flags.raw),
                               static_cast<u32>(params.fence.value), true)
        : std::optional<NativeSubmissionPlan>{};
    if (native && !native_plan) {
#ifdef PS5_NATIVE
        if (trace_impl)
            std::fprintf(stderr,
                         "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=impl reason=native-plan flags=%08x fence_value=%u\n",
                         impl_trace_ticket, static_cast<unsigned>(flags.raw),
                         static_cast<unsigned>(params.fence.value));
#endif
        return NvResult::BadParameter;
    }

    // A native GPU device may expose multiple FDs. A rejected or foreign
    // process must not cause InitChannel on another guest's address space.
    const Kernel::KProcess* native_owner = nullptr;
    std::shared_ptr<const std::atomic_bool> native_submission_lease;
    if (native) {
        const auto it = sessions.find(fd);
        const auto* owner = it == sessions.end() ? nullptr : core.GetSession(it->second);
        if (!owner || !owner->process) {
#ifdef PS5_NATIVE
            if (trace_impl)
                std::fprintf(stderr,
                             "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=impl reason=owner-session\n",
                             impl_trace_ticket);
#endif
            return NvResult::InvalidState;
        }
        native_owner = owner->process;
        // BindChannel is the sole publisher of this type-erased AS lease.
        // A surviving scheduler lease must not revive a revoked GSV VM.
        const auto as_owner = std::static_pointer_cast<nvhost_as_gpu>(
            channel_state->address_space_owner);
        if (!NativeEpochCurrent(fd) || !as_owner)
            return NvResult::InvalidState;
        native_submission_lease = as_owner->CaptureNativeSubmissionLease();
        if (!native_submission_lease)
            return NvResult::InvalidState;
        // The Nov-28 console trace opened/configured this FD before GSV
        // publication. Late ABI capture alone would turn native=0 into a
        // channel-disabled rejection. Adopt only a successful allocation from
        // this exact FD, revalidating the native ring count before enabling it.
        if (!native_gpfifo_configured && AdoptPreNativeGpfifo(fd))
            native_channel_enabled = true;
        if (!native_channel_enabled) {
#ifdef PS5_NATIVE
            if (trace_impl)
                std::fprintf(stderr,
                             "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=impl reason=channel-disabled\n",
                             impl_trace_ticket);
#endif
            return NvResult::InvalidState;
        }
        // An ENABLE/TSG ENABLE ioctl changes scheduling state only; it must
        // never bypass the GPFIFO setup contract or create a channel on an
        // unallocated ring at first submission.
        if (!native_gpfifo_configured)
            return NvResult::InvalidState;
        for (const auto& [other_fd, session_id] : sessions) {
            const auto* opened = core.GetSession(session_id);
            if (!opened || opened->process != native_owner) {
#ifdef PS5_NATIVE
                if (trace_impl)
                    std::fprintf(stderr,
                                 "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=impl reason=mixed-owner\n",
                                 impl_trace_ticket);
#endif
                return NvResult::InvalidState;
            }
        }
    }

    // Capture the exact source reservation before any channel mutation,
    // rather than asking the legacy cached min/max fence predicate twice.
    // The wait belongs to the command list and will be polled by the
    // existing native channel scheduler before executing its first word.
    if (native && flags.fence_wait.Value()) {
        try {
            auto lease = syncpoint_manager.CaptureNativeSyncpointLease(
                static_cast<u32>(params.fence.id));
            if (!lease) {
#ifdef PS5_NATIVE
                if (trace_impl)
                    std::fprintf(stderr,
                                 "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=impl reason=invalid-native-wait fence_id=%u fence_value=%u\n",
                                 impl_trace_ticket, static_cast<unsigned>(params.fence.id),
                                 static_cast<unsigned>(params.fence.value));
#endif
                return NvResult::BadParameter;
            }
            entries.native_syncpoint_wait.emplace(Tegra::NativeSyncpointWait{
                static_cast<u32>(params.fence.id), static_cast<u32>(params.fence.value),
                std::move(lease)});
        } catch (const std::bad_alloc&) {
            return NvResult::InsufficientMemory;
        }
    }

    // P2.7: every native GPFIFO entry must refer to a fully mapped GMMU
    // command span BEFORE InitChannel, owner binding or fence reservation.
    // A valid guest ioctl pointer only proves that the *list of headers*
    // was readable, not the GPU virtual addresses inside its entries.
    // Otherwise an unmapped command buffer can be read back as zero words
    // and falsely acknowledged as work submitted. Maxwell retains its
    // original command admission; the native mapper is synchronous here.
    if (native && channel_state->memory_manager) {
        for (const auto& command : entries.command_lists) {
            if (command.size == 0) continue;
            const u64 address = command.addr;
            const u64 bytes = static_cast<u64>(command.size) * sizeof(Tegra::CommandHeader);
            if (!channel_state->memory_manager->IsFullyMappedRange(address, bytes)) {
                LOG_ERROR(Service_NVDRV,
                          "Native GPFIFO rejected unmapped command span address={:#x} bytes={:#x}",
                          address, bytes);
#ifdef PS5_NATIVE
                if (trace_impl)
                    std::fprintf(stderr,
                                 "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=impl reason=unmapped-command address=%016llx bytes=%llu\n",
                                 impl_trace_ticket, static_cast<unsigned long long>(address),
                                 static_cast<unsigned long long>(bytes));
#endif
                return NvResult::InvalidSize;
            }
        }
    }

    // Lazily initialize channel when address space is available
    if (!channel_state->initialized && channel_state->memory_manager) {
        system.GPU().InitChannel(*channel_state, channel_state->program_id);
    }

    // A real native GPU channel requires a bound GMMU and initialized
    // command scheduler. Never acknowledge 2nd-gen submissions before those
    // resources exist, and never change the existing Switch 1 path.
#ifdef PS5_NATIVE
    // Capture the actual NVDRV -> GPFIFO boundary, including cases where a
    // guest submission is incorrectly treated as legacy. Bounded: quiet in
    // the rest of gameplay, and never prints guest memory contents.
    static std::atomic<unsigned> submissions{0};
    const auto n = submissions.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 24 || (n & (n - 1)) == 0)
        std::fprintf(stderr,
                     "EDEN_NS2_GPFIFO submit=%u native=%u initialized=%u gmmu=%u entries=%u flags=%08x\n",
                     n, static_cast<unsigned>(native),
                     static_cast<unsigned>(channel_state->initialized),
                     static_cast<unsigned>(channel_state->memory_manager != nullptr),
                     static_cast<unsigned>(params.num_entries),
                     static_cast<unsigned>(params.flags.raw));
#endif
    if (native && (!channel_state->initialized || !channel_state->memory_manager)) {
#ifdef PS5_NATIVE
        if (trace_impl)
            std::fprintf(stderr,
                         "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=impl reason=channel-not-ready initialized=%u gmmu=%u\n",
                         impl_trace_ticket, static_cast<unsigned>(channel_state->initialized),
                         static_cast<unsigned>(channel_state->memory_manager != nullptr));
#endif
        return NvResult::InvalidState;
    }
    // Bind only a validated process, after the channel has a real GMMU
    // and the complete native fence plan has already passed admission.
    // Only an authenticated Switch 2 channel may switch its address-space
    // texture layout. NS1 never enters this branch and keeps Maxwell tiling.
    if (native) {
        auto& native_channel_registry = NativeGpuChannelRegistry::Instance();
        if (!native_channel_registry.Bind(
                channel_state.get(), native_owner)) {
#ifdef PS5_NATIVE
            if (trace_impl)
                std::fprintf(stderr,
                             "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=impl reason=channel-bind\n",
                             impl_trace_ticket);
#endif
            return NvResult::InvalidState;
        }
        if (!native_channel_registry.AttachFaultNotifier(
                channel_state.get(), this, &nvhost_gpu::SignalNativeChannelFault))
            return NvResult::InvalidState;
        channel_state->memory_manager->EnableNativeTiling();

        // Preserve CPU-authored command words at the hardware submission
        // boundary. The guest is free to reuse/refill its ring after this
        // ioctl returns; the GPU worker must not accidentally execute a
        // later frame from the same addresses. GPU-dirty entries stay on the
        // existing SafeRead path, and semaphore provenance can invalidate
        // this snapshot before a CPU-produced dependency resumes.
        if (!channel_state->payload)
            return NvResult::InvalidState;
        std::size_t total_words = 0;
        for (const auto& command : entries.command_lists) {
            const std::size_t words =
                static_cast<std::size_t>(command.size);
            if (words >
                std::numeric_limits<std::size_t>::max() - total_words) {
                return NvResult::InvalidSize;
            }
            total_words += words;
        }
        try {
            entries.submitted_words.resize(total_words);
            entries.submitted_offsets.reserve(entries.command_lists.size());
            entries.submitted_valid.assign(entries.command_lists.size(), 0);
        } catch (const std::bad_alloc&) {
            return NvResult::InsufficientMemory;
        }
        entries.snapshot_epoch =
            channel_state->payload->dma_pusher.NativeSnapshotEpoch();
        // Eglantine fc8d2a94 exposed a real producer/consumer race: a
        // native command span can still be all zeroes at SubmitGPFIFO and be
        // populated before execution. An all-zero pushbuffer contains no
        // meaningful submitted command stream to preserve, so keep it on the
        // hardware-like execution-time fetch path for every native title.
        // Populated snapshots remain immutable and still protect against
        // consuming a later frame after guest ring reuse.
        std::size_t word_offset = 0;
        for (std::size_t i = 0; i < entries.command_lists.size(); ++i) {
            const auto& command = entries.command_lists[i];
            const std::size_t words =
                static_cast<std::size_t>(command.size);
            entries.submitted_offsets.push_back(word_offset);
            if (words != 0) {
                const std::size_t bytes = words * sizeof(Tegra::CommandHeader);
                if (!channel_state->memory_manager->IsMemoryDirty(
                        command.addr, bytes)) {
                    channel_state->memory_manager->ReadBlockUnsafe(
                        command.addr,
                        entries.submitted_words.data() + word_offset, bytes);
                    const auto* first = entries.submitted_words.data() + word_offset;
                    const bool empty = std::all_of(
                        first, first + words, [](const Tegra::CommandHeader& word) {
                            return word.argument == 0;
                        });
                    entries.submitted_valid[i] = !empty;
                }
            }
            word_offset += words;
        }
    }

    const auto bind_id = channel_state->bind_id;
    const u32 native_completion = native_plan ? native_plan->completion_count : 0;
    const auto push_gpu_entries = [&](Tegra::CommandList&& list) {
        if (native)
            list.native_submission_lease = native_submission_lease;
        gpu.PushGPUEntries(bind_id, std::move(list));
    };

    // The native wait is attached to entries, not a legacy FENCE_ACTION
    // packet. This leaves the historical Maxwell submission path intact.
    if (!native && flags.fence_wait.Value()) {
        if (flags.increment_value.Value()) {
            return NvResult::BadParameter;
        }

        // A legacy fence wait must not synthesize a GPU wait on an
        // unallocated syncpoint: no submission can ever advance it, so the
        // command list would stall forever. Keep the normal wait for an
        // allocated syncpoint and log only bounded scalar fields otherwise.
        if (!syncpoint_manager.IsSyncpointAllocated(params.fence.id)) {
            if (params.fence.value != 0) {
                LOG_WARNING(Service_NVDRV,
                            "SubmitGPFIFO waiting on unallocated syncpoint id={} value={}",
                            params.fence.id, params.fence.value);
            }
        } else if (!syncpoint_manager.IsFenceSignalled(params.fence)) {
            push_gpu_entries(Tegra::CommandList{BuildWaitCommandList(params.fence)});
        }
    }

    params.fence.id = channel_syncpoint;

    // Use the SAME reviewed native envelope that determined how many
    // completion commands the GPU queue will issue. Never reserve a fence
    // using a second, independently computed native increment count.
    const u32 increment = native
        ? native_plan->increment_total
        : (flags.fence_increment.Value() != 0 ? 2U : 0U) +
          (flags.increment_value.Value() != 0 ? u32{params.fence.value} : 0U);
    params.fence.value = syncpoint_manager.IncrementSyncpointMaxExt(channel_syncpoint, increment);
#ifndef PS5_NATIVE
    if (native) {
        static std::atomic<u32> host_samples{};
        const u32 sample = host_samples.fetch_add(1, std::memory_order_relaxed) + 1;
        if (sample <= 32 || (sample & (sample - 1)) == 0) {
            LOG_INFO(Service_NVDRV, "EDEN_HOST_NS2_SYNCPT_TARGET sample={} id={} target={} increment={} completion={} entries={}",
                     sample, static_cast<u32>(params.fence.id), static_cast<u32>(params.fence.value),
                     increment, native_completion, entries.command_lists.size());
        }
    }
#endif
    push_gpu_entries(std::move(entries));

    if (flags.fence_increment.Value()) {
        if (flags.suppress_wfi.Value()) {
            push_gpu_entries(
                Tegra::CommandList{BuildIncrementCommandList(params.fence)});
        } else {
            push_gpu_entries(
                Tegra::CommandList{BuildIncrementWithWfiCommandList(params.fence)});
        }
    }

    // The completed pushbuffer precedes its counter increment on the same
    // ordered GPU queue. Do not signal before work has been submitted.
    if (native_completion != 0) {
        push_gpu_entries(Tegra::CommandList{
            flags.suppress_wfi.Value()
                ? BuildIncrementCommandList(params.fence, native_completion)
                : BuildIncrementWithWfiCommandList(params.fence, native_completion)});
    }

    // Switch's submit struct defines flags as input. Preserve the accepted
    // value on native Ioctl2 H:0x1B replies; OunceVK verifies it byte-for-byte.
    // Maxwell/NS1 keeps Eden's historical zero-on-return behaviour.
    if (!native)
        flags.raw = 0;

    return NvResult::Success;
}

Core::Memory::Memory& nvhost_gpu::GetSessionMemory(DeviceFD fd) {
    if (const auto it = sessions.find(fd); it != sessions.end())
        if (auto* const session = core.GetSession(it->second);
            session != nullptr && session->process != nullptr)
            return session->process->GetMemory();

    LOG_ERROR(Service_NVDRV, "No session for fd={}, falling back to application memory", fd);
    return system.ApplicationMemory();
}

NvResult nvhost_gpu::SubmitGPFIFOBase1(IoctlSubmitGpfifo& params,
                                       std::span<Tegra::CommandListHeader> commands, DeviceFD fd,
                                       bool kickoff) {
#ifdef PS5_NATIVE
    unsigned base_trace_ticket{};
    const bool trace_base = NextDetailedGpfifoTrace(g_gpfifo_base_trace, base_trace_ticket);
    if (trace_base)
        std::fprintf(stderr,
                     "EDEN_NS2_GPFIFO_BASE ticket=%u route=%s entries=%u span=%zu address=%016llx flags=%08x\n",
                     base_trace_ticket, kickoff ? "base1-kickoff" : "base1-submit",
                     static_cast<unsigned>(params.num_entries), commands.size(),
                     static_cast<unsigned long long>(params.address),
                     static_cast<unsigned>(params.flags.raw));
#endif
    // Kickoff H:0x1b passes only the fixed ioctl header. Its GPFIFO list
    // lives in guest memory at params.address, NOT in the inline variable
    // span (which may legitimately be empty). Comparing its count against
    // commands.size() silently rejected the native GPU's first submission.
    // Bound pointer-backed lists independently before allocation/guest read.
    constexpr u32 MaxKickoffEntries = 1U << 16; // 512 KiB of 8-byte headers
    Core::Memory::Memory* kickoff_memory = nullptr;
    if (kickoff) {
        if (params.num_entries > MaxKickoffEntries ||
            (params.num_entries != 0 && params.address == 0)) {
#ifdef PS5_NATIVE
            if (trace_base)
                std::fprintf(stderr,
                             "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=base1 reason=kickoff-shape entries=%u address=%016llx\n",
                             base_trace_ticket, static_cast<unsigned>(params.num_entries),
                             static_cast<unsigned long long>(params.address));
#endif
            return NvResult::InvalidSize;
        }
        // A pointer-backed command list must be read from the exact owner
        // process for THIS FD. GetSessionMemory's legacy fallback to the
        // application process would otherwise read a different title's RAM.
        const auto it = sessions.find(fd);
        const auto* session = it == sessions.end() ? nullptr : core.GetSession(it->second);
        if (!session || !session->process) {
#ifdef PS5_NATIVE
            if (trace_base)
                std::fprintf(stderr,
                             "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=base1 reason=session\n",
                             base_trace_ticket);
#endif
            return NvResult::InvalidState;
        }
        kickoff_memory = &session->process->GetMemory();
        // A native FIFO pointer is guest-controlled. A partial/unmapped
        // ReadBlock can return zero-filled commands yet still acknowledge
        // the GPU fence as if real work had been submitted. Require that
        // every header belongs to this FD's actual guest address space.
        if (UsesNativeAbi(fd) &&
            !NativeGpfifoGuestHeadersReadable(
                params.address, params.num_entries,
                sizeof(Tegra::CommandListHeader),
                [&](std::uint64_t address, std::size_t bytes) {
                    return kickoff_memory->IsValidVirtualAddressRange(address, bytes);
                })) {
#ifdef PS5_NATIVE
            if (trace_base)
                std::fprintf(stderr,
                             "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=base1 reason=guest-header-range entries=%u address=%016llx\n",
                             base_trace_ticket, static_cast<unsigned>(params.num_entries),
                             static_cast<unsigned long long>(params.address));
#endif
            return NvResult::InvalidSize;
        }
    } else if (params.num_entries > commands.size()) {
#ifdef PS5_NATIVE
        if (trace_base)
            std::fprintf(stderr,
                         "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=base1 reason=inline-span entries=%u span=%zu\n",
                         base_trace_ticket, static_cast<unsigned>(params.num_entries),
                         commands.size());
#endif
        UNIMPLEMENTED();
        return NvResult::InvalidSize;
    }

    Tegra::CommandList entries;
    try {
        // Size the guest command list before any fence is reserved; a host
        // OOM must return NVDRV InsufficientMemory, not unwind through IPC.
        entries.command_lists.resize(params.num_entries, boost::container::default_init);
    } catch (const std::bad_alloc&) {
        return NvResult::InsufficientMemory;
    }
    // A zero-entry submission can still carry a syncpoint fence. Never
    // hand a null vector pointer to guest ReadBlock or libc memcpy(0).
    if (params.num_entries != 0) {
        if (kickoff) {
            // Use the same admitted process memory, never the legacy FD
            // fallback. The map can change after the range check: ReadBlock
            // is authoritative and a partial read must not reserve a fence.
            if (!kickoff_memory->ReadBlock(params.address, entries.command_lists.data(),
                    static_cast<std::size_t>(params.num_entries) * sizeof(Tegra::CommandListHeader))) {
                return NvResult::InvalidSize;
            }
        } else {
            std::memcpy(entries.command_lists.data(), commands.data(),
                        params.num_entries * sizeof(Tegra::CommandListHeader));
        }
    }

    return SubmitGPFIFOImpl(params, std::move(entries), fd);
}

NvResult nvhost_gpu::SubmitGPFIFOBase2(IoctlSubmitGpfifo& params,
                                       std::span<const Tegra::CommandListHeader> commands, DeviceFD fd) {
#ifdef PS5_NATIVE
    unsigned base_trace_ticket{};
    const bool trace_base = NextDetailedGpfifoTrace(g_gpfifo_base_trace, base_trace_ticket);
    if (trace_base)
        std::fprintf(stderr,
                     "EDEN_NS2_GPFIFO_BASE ticket=%u route=base2-kickoff entries=%u span=%zu flags=%08x\n",
                     base_trace_ticket, static_cast<unsigned>(params.num_entries),
                     commands.size(), static_cast<unsigned>(params.flags.raw));
#endif
    if (params.num_entries > commands.size()) {
#ifdef PS5_NATIVE
        if (trace_base)
            std::fprintf(stderr,
                         "EDEN_NS2_GPFIFO_REJECT ticket=%u stage=base2 reason=inline-span entries=%u span=%zu\n",
                         base_trace_ticket, static_cast<unsigned>(params.num_entries),
                         commands.size());
#endif
        UNIMPLEMENTED();
        return NvResult::InvalidSize;
    }

    Tegra::CommandList entries;
    try {
        // Size the guest command list before any fence is reserved; a host
        // OOM must return NVDRV InsufficientMemory, not unwind through IPC.
        entries.command_lists.resize(params.num_entries, boost::container::default_init);
    } catch (const std::bad_alloc&) {
        return NvResult::InsufficientMemory;
    }
    // Ioctl2 H:0x1b may carry a fence-only zero-entry submit, just like
    // Ioctl H:0x1b/H:0x8. A zero-length memcpy on null vector/span data
    // pointers is not guaranteed valid by the C/C++ memory contract.
    if (params.num_entries != 0)
        std::memcpy(entries.command_lists.data(), commands.data(),
                    params.num_entries * sizeof(Tegra::CommandListHeader));
    return SubmitGPFIFOImpl(params, std::move(entries), fd);
}

NvResult nvhost_gpu::GetWaitbase(IoctlGetWaitbase& params) {
    LOG_INFO(Service_NVDRV, "called, unknown={:#x}", params.unknown);

    params.value = 0; // Seems to be hard coded at 0
    return NvResult::Success;
}

NvResult nvhost_gpu::ChannelSetTimeout(IoctlChannelSetTimeout& params) {
    LOG_INFO(Service_NVDRV, "called, timeout={:#x}", params.timeout);

    return NvResult::Success;
}

NvResult nvhost_gpu::ChannelSetTimeslice(IoctlSetTimeslice& params) {
    LOG_INFO(Service_NVDRV, "called, timeslice={:#x}", params.timeslice);

    if (params.timeslice < 1000 || params.timeslice > 5000) {
        return NvResult::BadParameter;
    }

    channel_timeslice = params.timeslice;

    return NvResult::Success;
}

Kernel::KEvent* nvhost_gpu::QueryEvent(u32 event_id) {
    switch (event_id) {
    case 1:
        return sm_exception_breakpoint_int_report_event;
    case 2:
        return sm_exception_breakpoint_pause_report_event;
    case 3:
        return error_notifier_event;
    default:
        LOG_CRITICAL(Service_NVDRV, "Unknown Ctrl GPU Event {}", event_id);
        return nullptr;
    }
}

Kernel::KEvent* nvhost_gpu::QueryEvent(DeviceFD fd, u32 event_id) {
    // OunceVK configures independent 3D and copy /dev/nvhost-gpu FDs and
    // queries event 7 on each one. Admission is therefore descriptor-scoped:
    // multiple live native channels are valid and must not make id 7
    // ambiguous. A stale native epoch must not expose a live event from a
    // later process generation.
    if (UsesNativeAbi(fd) && !NativeEpochCurrent(fd))
        return nullptr;
    if (event_id == 7)
        return UsesNativeAbi(fd) ? error_notifier_event : nullptr;
    return QueryEvent(event_id);
}

bool nvhost_gpu::AdoptPreNativeGpfifo(DeviceFD fd) {
    const auto allocation = pre_native_gpfifo_entries.find(fd);
    if (allocation == pre_native_gpfifo_entries.end())
        return false;
    if (!NativeEpochCurrent(fd) ||
        !ValidNativeGpfifoLegacyAllocationCount(allocation->second)) {
        return false;
    }
    native_gpfifo_configured = true;
    pre_native_gpfifo_entries.erase(allocation);
    return true;
}

bool nvhost_gpu::UsesNativeAbi(DeviceFD fd) {
    // ABI identity is descriptor-scoped and sticky once captured. Some NS2
    // runtimes open /dev/nvhost-gpu before GSV publishes the process epoch.
    // Serialize the first late capture: ioctls and QueryEvent can reach this
    // before taking channel_mutex, so a mutable map in a const probe races.
    const std::scoped_lock identity_lock{native_identity_mutex};
    const auto session_it = sessions.find(fd);
    if (session_it == sessions.end())
        return false;
    if (native_generations.contains(fd))
        return true;
    const auto* session = core.GetSession(session_it->second);
    if (!session || !session->process)
        return false;
    if (const auto ticket =
            NativeGpuProcessRegistry::Instance().CaptureTicket(session->process)) {
        native_generations.emplace(fd, ticket->generation);
        return true;
    }
    return false;
}

bool nvhost_gpu::NativeEpochCurrent(DeviceFD fd) const {
    const std::scoped_lock identity_lock{native_identity_mutex};
    const auto session_it = sessions.find(fd);
    const auto generation_it = native_generations.find(fd);
    if (session_it == sessions.end() || generation_it == native_generations.end())
        return false;
    const auto* session = core.GetSession(session_it->second);
    if (!session || !session->process)
        return false;
    return NativeGpuProcessRegistry::Instance().IsCurrent(
        {session->process, generation_it->second});
}
} // namespace Service::Nvidia::Devices
