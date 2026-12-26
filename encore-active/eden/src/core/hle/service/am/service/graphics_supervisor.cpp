// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
// Successful NS2 supervisor commands have real kernel IPC backing, but
// NO native NVDRV address space, event, worker, queue or PS5 rendering path.
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
#include <cstdio>
#endif
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cmath>
#include "common/logging.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include <memory>
#include <limits>
#include <chrono>
#include <mutex>
#include <new>
#include <vector>
#include "core/hle/service/nvdrv/nvdrv_interface.h"
#include "core/hle/service/nvdrv/core/container.h"
#include "core/hle/service/nvdrv/core/syncpoint_manager.h"
#include "core/hle/service/nvdrv/core/nvmap.h"
#include "core/hle/service/nvdrv/nvdrv.h"
#include "core/hle/service/nvdrv/devices/nvhost_as_gpu.h"
#include "core/hle/service/nvdrv/devices/native_gpu_process_registry.h"
#include "core/hle/kernel/k_memory_block.h"
#include "core/hle/service/sm/sm.h"
#include <span>
#include "core/core.h"
#include "video_core/gpu.h"
#include "core/hle/kernel/k_client_session.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_transfer_memory.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_memory_block.h"
#include "core/hle/kernel/k_scoped_resource_reservation.h"
#include "core/hle/kernel/k_session.h"
#include "core/hle/kernel/svc_results.h"
#include "core/hle/service/am/service/gpu_session.h"
#include "core/hle/service/am/service/graphics_supervisor.h"
#include "core/hle/service/am/service/graphics_video_decoder_session.h"
#include "core/hle/service/am/service/native_image_layout.h"
#include "core/hle/service/ipc_helpers.h"
#include "core/hle/service/kernel_helpers.h"
#include "core/hle/service/server_manager.h"
#include "core/core_timing.h"
#include "core/memory.h"
// Lichii nx2_gsv: calls through Core::System::Host1x() require the complete Host1x type.
// Keep this dependency direct; do not rely on unrelated transitive GPU headers.
#include "video_core/host1x/host1x.h"
#include "video_core/host1x/syncpoint_manager.h"
#include "core/hle/kernel/k_hardware_timer.h"
#include "core/hle/kernel/k_readable_event.h"
#include "core/hle/kernel/k_synchronization_object.h"
#include "core/hle/kernel/k_transfer_memory.h"
#include "core/hle/service/nvnflinger/buffer_queue_producer.h"
#include "core/hle/service/nvnflinger/buffer_transform_flags.h"
#include "core/hle/service/nvnflinger/ui/graphic_buffer.h"
#include "core/hle/service/vi/application_display_service.h"
#include "core/hle/service/vi/container.h"
#include "core/hle/service/vi/manager_root_service.h"
#include "core/hle/service/vi/vi_types.h"

namespace Service::AM {
namespace GB = GraphicsSupervisorBootstrap;
static Result TranslateBootstrap(GB::Status status) {
    switch (status) {
    case GB::Status::Success:         return ResultSuccess;
    case GB::Status::InvalidPacket:   return Kernel::ResultInvalidCombination;
    case GB::Status::InvalidHandle:   return Kernel::ResultInvalidHandle;
    case GB::Status::InvalidState:    return Kernel::ResultInvalidState;
    case GB::Status::InvalidArgument: return Kernel::ResultInvalidArgument;
    case GB::Status::Unsupported:     return Kernel::ResultNotImplemented;
    }
    return Kernel::ResultNotImplemented;
}
static Result CreateMetadataSession(Core::System& system, HLERequestContext& ctx,
                                    std::shared_ptr<ServiceFrameworkBase> handler,
                                    Kernel::KClientSession** out_client) {
    auto& kernel = system.Kernel();
    Kernel::KScopedResourceReservation reservation{
        kernel, Kernel::GetCurrentProcessPointer(kernel), Kernel::LimitableResource::SessionCountMax};
    R_UNLESS(reservation.Succeeded(), Kernel::ResultLimitReached);
    auto& server = ctx.GetManager()->GetServerManager();
    // A host request manager can allocate. Reserve it before committing
    // the kernel session so OOM cannot orphan a live session/guest handle.
    std::shared_ptr<SessionRequestManager> manager;
    try {
        manager = std::make_shared<SessionRequestManager>(kernel, server);
        manager->SetSessionHandler(std::move(handler));
    } catch (const std::bad_alloc&) {
        return Kernel::ResultOutOfResource;
    }
    auto* session = Kernel::KSession::Create(kernel);
    R_UNLESS(session != nullptr, Kernel::ResultOutOfResource);
    session->Initialize(kernel, nullptr, 0);
    reservation.Commit();
    Kernel::KSession::Register(kernel, session);
    // RegisterSession may fail or allocate after the quota was committed.
    // Until the server accepts its endpoint, close BOTH endpoints so that
    // guest session quota and the process-owned kernel objects are returned.
    // Match the already-reviewed GPU worker session rollback contract.
    bool transferred_to_server = false;
    SCOPE_EXIT {
        if (!transferred_to_server) {
            session->GetClientSession().Close(kernel);
            session->GetServerSession().Close(kernel);
        }
    };
    Result registered = Kernel::ResultOutOfResource;
    try {
        registered = server.RegisterSession(&session->GetServerSession(), std::move(manager));
    } catch (const std::bad_alloc&) {
        return Kernel::ResultOutOfResource;
    }
    R_TRY(registered);
    transferred_to_server = true;
    *out_client = &session->GetClientSession();
    R_SUCCEED();
}

static void NativeTipcReplyWords(HLERequestContext& ctx, std::initializer_list<u32> words) {
    IPC::ResponseBuilder rb{ctx, static_cast<u32>(2 + words.size())};
    rb.PushRaw<u32>(ResultSuccess.raw);
    for (const u32 word : words) rb.PushRaw<u32>(word);
}


static std::optional<NativeVideoImageLayout> CalculateChatCameraImageLayout(
    std::span<const u32> preference, u32 count) {
    // MKW 1.8.0 asks for three 384x216 local-camera images with format 0x38.
    // GSV 1211 uses the same Nx2CalculateImageLayout formula as 1291 sizing,
    // including count max(1,count) and every non-FP16 format as four bytes.
    return CalculateChatVideoImageLayout(preference, count);
}

// Lichii GSV 1121 returns a MOVE gpu_time service session, not a zeroed
// placeholder handle. Keep the native child session alive for SDK startup;
// unsupported timing requests report an explicit HIPC error.
class INativeGpuTimeSession final : public ServiceFramework<INativeGpuTimeSession> {
public:
    explicit INativeGpuTimeSession(Core::System& sys)
        : ServiceFramework{sys, "nx2:gpu_time"} {
        static const FunctionInfo functions[] = {
            {0, &INativeGpuTimeSession::Handshake, "Handshake"},
            {11, &INativeGpuTimeSession::QueryApplicationGpuTimeSpan,
             "QueryApplicationGpuTimeSpan"},
        };
        RegisterHandlersTipc(functions);
    }
private:
    void Handshake(HLERequestContext& ctx) {
        const auto* p = ctx.CommandBuffer();
        NativeTipcReplyWords(ctx, {p[2], p[3]});
    }
    void QueryApplicationGpuTimeSpan(HLERequestContext& ctx) {
        // GSV 1121 returns this child; TIPC 11 has wire command 27.
        // The SDK asks how long the guest application was scheduled in
        // [begin, end], not how long Vulkan was busy. On this guest GPU
        // timeline the one running guest owns the interval, as in nxnative.
        const std::span<const u32> packet{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH};
        const auto span = GraphicsSupervisorProtocol::DecodeApplicationGpuScheduledSpan(packet);
        if (!span) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidCombination.raw);
            return;
        }
        NativeTipcReplyWords(ctx, {static_cast<u32>(*span), static_cast<u32>(*span >> 32)});
    }
};

class INativeSyncptSession final : public ServiceFramework<INativeSyncptSession> {
public:
    explicit INativeSyncptSession(Core::System& system_)
        : ServiceFramework{system_, "nx2:syncpt"}, m_context{system_, "nx2:syncpt"} {
        static const FunctionInfo f[] = {
            {0, &INativeSyncptSession::Handshake, "Handshake"},
            {1, &INativeSyncptSession::GetCount, "GetCount"},
            {21, &INativeSyncptSession::ConfigureSlots, "ConfigureSlots"},
            {22, &INativeSyncptSession::GetSlotEvent, "GetSlotEvent"},
            {103, &INativeSyncptSession::QueryCounter, "QueryCounter"},
            {201, &INativeSyncptSession::RequestSlotEvent, "RequestSlotEvent"},
            {202, &INativeSyncptSession::CancelSlotEvent, "CancelSlotEvent"},
        };
        RegisterHandlersTipc(f);
    }
    ~INativeSyncptSession() override {
        {
            std::scoped_lock lk{m_shared->mutex};
            m_shared->alive = false;
        }
        for (auto& request : m_requests) Cancel(request);
        for (auto* event : m_events) if (event) m_context.CloseEvent(event);
    }
    Result HandleSyncRequest(Kernel::KServerSession& session, HLERequestContext& ctx) override {
#ifdef PS5_NATIVE
        if (ctx.IsTipc()) {
            const auto n = m_trace_count.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 32 || (n & (n - 1)) == 0) {
                std::fprintf(stderr,
                    "EDEN_NS2_IPC owner=syncpt cmd=%u known=%u count=%u\n",
                    static_cast<unsigned>(ctx.GetCommand()),
                    static_cast<unsigned>(handlers_tipc.contains(ctx.GetCommand())), n);
            }
        }
#endif
        return ServiceFrameworkBase::HandleSyncRequest(session, ctx);
    }
private:
    static constexpr u32 HostSyncpoints = Tegra::Host1x::SyncpointManager::NUM_MAX_SYNCPOINTS;
    static constexpr u32 MaxSlots = GraphicsSupervisorProtocol::SyncptLegacySlots;
    struct SlotRequest {
        u32 syncpoint{};
        bool wide{};
        bool native{};
        std::atomic<bool> pending{};
        Tegra::Host1x::SyncpointManager::ActionHandle handle{};
    };
    struct SharedState {
        std::mutex mutex;
        bool alive{true};
    };
    Kernel::KEvent* EventFor(u32 slot) {
        if (slot >= m_configured_slots) return nullptr;
        auto*& event = m_events[slot];
        if (event) return event;
        char name[48]{};
        std::snprintf(name, sizeof(name), "nx2:syncpt:Slot%u", slot);
        try {
            event = m_context.CreateEvent(name);
        } catch (const std::bad_alloc&) {
            event = nullptr;
        }
        return event;
    }
    void Handshake(HLERequestContext& ctx) {
        const auto* w = ctx.CommandBuffer();
        NativeTipcReplyWords(ctx, {w[2], w[3]});
    }
    void GetCount(HLERequestContext& ctx) {
        NativeTipcReplyWords(ctx, {GraphicsSupervisorProtocol::SyncptAdvertisedSlots});
    }
    void ConfigureSlots(HLERequestContext& ctx) {
        const std::span<const u32> packet{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH};
        const auto count = GraphicsSupervisorProtocol::DecodeSyncptSlotCount(packet);
        Result result = Kernel::ResultInvalidCombination;
        if (count) {
            // Do not revoke a slot with a live event or asynchronous callback.
            // All handlers for this service are serialized by LockService.
            const bool live_outside = std::any_of(
                m_events.begin() + *count, m_events.end(),
                [](const auto* event) { return event != nullptr; });
            result = Kernel::ResultInvalidState;
            if (!live_outside) {
                m_configured_slots = *count;
                result = ResultSuccess;
            }
        }
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
    }
    void QueryCounter(HLERequestContext& ctx) {
        const auto* packet = ctx.CommandBuffer();
        if (packet[0] != 16 + 103 || packet[1] != 1) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidCombination.raw);
            return;
        }
        const u32 syncpoint = ~packet[2];
        // libounce reports mode 0 for this producer: the observable value is
        // the low 32-bit Host1x guest counter with wrapping comparison. This
        // is advanced by the GPU command processor when it reaches the
        // syncpoint increment, matching Lichii/Eglantine and hardware's
        // producer-counter contract. The strict renderer-retired 64-bit
        // counter remains available for explicitly wide (mode 1) waits.
        auto& manager = system.Host1x().GetSyncpointManager();
        const bool display_release = manager.IsNativeDisplayReleaseId(syncpoint);
        const u64 value = display_release ? manager.GetNativeGuestSyncpointValue(syncpoint)
            : syncpoint < HostSyncpoints
                ? static_cast<u64>(manager.GetGuestSyncpointValue(syncpoint))
                : std::numeric_limits<u64>::max();
        // Bounded qualification: correlate the queried producer with NVDRV's
        // reserved target, without changing counter semantics.
        const auto sample = ++m_counter_queries;
        if (sample <= 32 || (sample & (sample - 1)) == 0) {
#ifdef PS5_NATIVE
            std::fprintf(stderr,
                "EDEN_NS2_SYNCPT_QUERY sample=%llu id=%u guest=%llu retired=%u\n",
                static_cast<unsigned long long>(sample), syncpoint,
                static_cast<unsigned long long>(value),
                syncpoint < HostSyncpoints
                    ? system.Host1x().GetSyncpointManager().GetHostSyncpointValue(syncpoint)
                    : 0U);
#else
            LOG_INFO(Service_NVDRV, "EDEN_HOST_NS2_SYNCPT_QUERY sample={} id={} guest={} retired={}",
                     sample, syncpoint, value,
                     syncpoint < HostSyncpoints
                         ? system.Host1x().GetSyncpointManager().GetHostSyncpointValue(syncpoint)
                         : 0U);
#endif
        }
        NativeTipcReplyWords(ctx, {static_cast<u32>(value), static_cast<u32>(value >> 32),
                                   display_release ? 1U : 0U});
    }
    void GetSlotEvent(HLERequestContext& ctx) {
        const u32 slot = ctx.CommandBuffer()[2];
        auto* event = EventFor(slot);
        if (!event) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(slot >= m_configured_slots ? Kernel::ResultInvalidArgument.raw
                                               : Kernel::ResultOutOfResource.raw);
            return;
        }
        auto* readable = &event->GetReadableEvent();
        // libounce gsvSyncCreateEvent requests SfOutHandleAttr_HipcMove for
        // sync command 22. Keep the service-owned event and transfer one
        // explicitly opened readable reference to the guest.
        if (!readable->Open(system.Kernel())) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidState.raw);
            return;
        }
        try {
            ctx.AddMoveObject(readable);
        } catch (const std::bad_alloc&) {
            readable->Close(system.Kernel());
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultOutOfResource.raw);
            return;
        }
        IPC::ResponseBuilder rb{ctx, 2, 0, 1};
        rb.Push(ResultSuccess.raw);
    }
    void RequestSlotEvent(HLERequestContext& ctx) {
        const auto* w = ctx.CommandBuffer();
        const auto wait = GraphicsSupervisorProtocol::DecodeSyncpointWait(
            std::span<const u32>{w, IPC::COMMAND_BUFFER_LENGTH});
        if (!wait) {
#ifdef PS5_NATIVE
            {
                static std::atomic<u32> reject_trace{};
                const auto n = reject_trace.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 32 || (n & (n - 1)) == 0)
                    std::fprintf(stderr,
                        "EDEN_NS2_SYNCPT_WAIT_REJECT count=%u words=%08X,%08X,%08X,%08X,%08X,%08X,%08X,%08X\n",
                        n, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
            }
#endif
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidCombination.raw);
            return;
        }
        const u32 slot = wait->slot;
        const u32 syncpoint = wait->id;
        const u64 value = wait->threshold;
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> wait_trace{};
            const auto n = wait_trace.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 48 || (n & (n - 1)) == 0) {
                auto& trace_manager = system.Host1x().GetSyncpointManager();
                const bool host_id =
                    syncpoint < Tegra::Host1x::SyncpointManager::NUM_MAX_SYNCPOINTS;
                const bool native_id =
                    syncpoint < Tegra::Host1x::SyncpointManager::NativeSyncpointCount;
                std::fprintf(stderr,
                    "EDEN_NS2_SYNCPT_WAIT slot=%u id=%u target=%llu wide=%u "
                    "mode=%08X guest=%u host=%u native=%llu count=%u\n",
                    slot, syncpoint, static_cast<unsigned long long>(value),
                    unsigned(wait->wide), wait->mode,
                    host_id ? trace_manager.GetGuestSyncpointValue(syncpoint) : 0U,
                    host_id ? trace_manager.GetHostSyncpointValue(syncpoint) : 0U,
                    native_id
                        ? static_cast<unsigned long long>(
                              trace_manager.GetNativeGuestSyncpointValue(syncpoint))
                        : 0ULL,
                    n);
            }
        }
#endif
        auto* event = EventFor(slot);
        if (!event) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(slot >= m_configured_slots ? Kernel::ResultInvalidArgument.raw
                                               : Kernel::ResultOutOfResource.raw);
            return;
        }
        auto& request = m_requests[slot];
        Cancel(request);
        event->Clear(system.Kernel());
        using Syncpoints = Tegra::Host1x::SyncpointManager;
        if (syncpoint >= Syncpoints::NativeSyncpointCount) {
            event->Signal(system.Kernel());
            NativeTipcReplyWords(ctx, {});
            return;
        }
        request.syncpoint = syncpoint;
        request.wide = wait->wide;
        // Display-release IDs are produced by IncrementNativeDisplayRelease,
        // which advances only native_guest_actions. A mode-0 wait on such an
        // ID must therefore still use the native wrapping comparator; using
        // the legacy wrapping queue can never observe the increment.
        request.native = Syncpoints::IsNativeDisplayReleaseId(syncpoint);
        request.pending.store(true, std::memory_order_release);
        auto& manager = system.Host1x().GetSyncpointManager();
        auto complete = [shared=m_shared, &kernel=system.Kernel(), request=&request, event] {
            std::scoped_lock lk{shared->mutex};
            if (!shared->alive) return;
            request->pending.store(false, std::memory_order_release);
            event->Signal(kernel);
        };
        // Mode 0 is the low 32-bit producer counter exposed by command 103.
        // Do not delay it behind a renderer fence: that created a circular
        // startup wait in Pokopia after valid native GPFIFO submissions.
        // Mode 1 retains the renderer-retired 64-bit path.
        request.handle = (wait->wide || request.native)
            ? manager.RegisterNativeGuestAction(syncpoint, value, wait->wide,
                                                std::move(complete))
            : manager.RegisterWrappingGuestAction(syncpoint, static_cast<u32>(value),
                                                  std::move(complete));
        NativeTipcReplyWords(ctx, {});
    }
    void CancelSlotEvent(HLERequestContext& ctx) {
        const u32 slot = ctx.CommandBuffer()[2];
        if (slot >= m_configured_slots) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidArgument.raw);
            return;
        }
        Cancel(m_requests[slot]);
        auto* event = EventFor(slot);
        if (!event) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultOutOfResource.raw);
            return;
        }
        event->Signal(system.Kernel());
        NativeTipcReplyWords(ctx, {});
    }
    bool Cancel(SlotRequest& request) {
        // The callback clears pending BEFORE signalling. Even if pending is
        // false, a nonzero handle can still be executing. Deregister the
        // exact counter family used by this slot and join before reuse.
        const bool was_pending = request.pending.exchange(false, std::memory_order_acq_rel);
        if (request.handle != 0) {
            auto& manager = system.Host1x().GetSyncpointManager();
            if (request.wide || request.native)
                manager.DeregisterNativeGuestAction(request.syncpoint, request.handle);
            else
                manager.DeregisterWrappingGuestAction(request.syncpoint, request.handle);
            request.handle = 0;
        }
        request.wide = false;
        request.native = false;
        return was_pending;
    }
    KernelHelpers::ServiceContext m_context;
    std::array<Kernel::KEvent*, MaxSlots> m_events{};
    std::array<SlotRequest, MaxSlots> m_requests{};
    u32 m_configured_slots{MaxSlots};
    std::shared_ptr<SharedState> m_shared = std::make_shared<SharedState>();
    std::atomic<u32> m_trace_count{};
    u64 m_counter_queries{};
};

struct NativeSyncptState : std::enable_shared_from_this<NativeSyncptState> {
    static constexpr u32 ValuesOffset = 0x40;
    static constexpr u32 RoSummaryOffset = 0x1040;
    static constexpr u32 RoBitsOffset = 0x1100;
    static constexpr u32 RwSummaryOffset = 0x0;
    static constexpr u32 RwBitsOffset = 0x100;
    static constexpr u32 HostSyncpoints = Tegra::Host1x::SyncpointManager::NUM_MAX_SYNCPOINTS;
    static constexpr u32 NativeSyncpoints = Tegra::Host1x::SyncpointManager::NativeSyncpointCount;
    static constexpr std::chrono::nanoseconds PollInterval{std::chrono::microseconds{500}};

    NativeSyncptState(Core::System& system_, Kernel::KProcess* process_)
        : system{system_}, process{process_}, context{system_, "nx2:gsv:syncpt"} {}
    ~NativeSyncptState() {
        Shutdown();
        for (auto* event : events) if (event) context.CloseEvent(event);
        // Weak callbacks retain this state while touching the guest pages.
        for (auto* backing : transfer_backings) if (backing) backing->Close(system.Kernel());
    }
    void Shutdown() {
        if (stopped.exchange(true, std::memory_order_acq_rel)) return;
        if (memory) system.Host1x().GetSyncpointManager().SetGuestMirror({});
        if (poll) {
            system.CoreTiming().UnscheduleEvent(poll);
            poll.reset();
        }
    }
    static size_t TipcDataOffset(const u32* w) {
        if ((w[1] & 0x80000000) == 0) return 2;
        const u32 desc = w[2];
        return 3 + ((desc & 1) ? 2 : 0) + ((desc >> 1) & 0xF) + ((desc >> 5) & 0xF);
    }
    bool EnsureEvents() {
        if (events[0] && events[1]) return true;
        try {
            if (!events[0]) events[0] = context.CreateEvent("nx2:gsv:SyncptRequest");
            if (!events[1]) events[1] = context.CreateEvent("nx2:gsv:SyncptNotify");
        } catch (const std::bad_alloc&) {
            return false;
        }
        return events[0] && events[1];
    }
    void Attach(HLERequestContext& ctx) {
        const auto* w = ctx.CommandBuffer();
        const size_t data = TipcDataOffset(w);
        if (data + 1 >= IPC::COMMAND_BUFFER_LENGTH) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidCombination.raw);
            return;
        }
        auto rw = ctx.GetObjectFromHandle<Kernel::KTransferMemory>(ctx.GetCopyHandle(0));
        auto ro = ctx.GetObjectFromHandle<Kernel::KTransferMemory>(ctx.GetCopyHandle(1));
        if (rw.IsNull() || ro.IsNull() || rw->GetOwner() != process || ro->GetOwner() != process ||
            rw.GetPointerUnsafe() == ro.GetPointerUnsafe() ||
            rw->GetSize() < 0x1000 || ro->GetSize() < 0x2000) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidHandle.raw);
            return;
        }
        if (!EnsureEvents()) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultOutOfResource.raw);
            return;
        }
        if (memory != nullptr) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidState.raw);
            return;
        }
        // Keep the actual transfer objects and page locks until the final
        // asynchronous owner releases this state, not just for this IPC.
        auto* rw_backing = rw.GetPointerUnsafe();
        auto* ro_backing = ro.GetPointerUnsafe();
        if (!rw_backing->Open(system.Kernel())) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidState.raw);
            return;
        }
        if (!ro_backing->Open(system.Kernel())) {
            rw_backing->Close(system.Kernel());
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidState.raw);
            return;
        }
        transfer_backings = {rw_backing, ro_backing};
        const u32 requested = w[data + 1];
        count = std::min<u32>(requested, (0x1000 - 0x40) / 8);
        memory = &ro->GetOwner()->GetMemory();
        rw_address = GetInteger(rw->GetSourceAddress());
        ro_address = GetInteger(ro->GetSourceAddress());
        memory->Write32(ro_address + 0x00, 1);
        memory->Write32(ro_address + 0x04, 0);
        memory->Write32(ro_address + 0x08, count);
        memory->Write32(ro_address + 0x0c, ValuesOffset);
        memory->Write32(ro_address + 0x10, RwSummaryOffset);
        memory->Write32(ro_address + 0x14, RoSummaryOffset);
        memory->Write32(ro_address + 0x18, RwBitsOffset);
        memory->Write32(ro_address + 0x1c, RoBitsOffset);
        UpdateValues();
        Install();
        IPC::ResponseBuilder rb{ctx, 2, 2, 0};
        rb.Push(ResultSuccess.raw);
        rb.PushCopyObjects(ctx, *events[0]);
        rb.PushCopyObjects(ctx, events[1]->GetReadableEvent());
    }
    bool UpdateValues(std::array<u64, 0x40>* changed=nullptr) {
        if (!memory || stopped.load(std::memory_order_acquire)) return false;
        auto& manager = system.Host1x().GetSyncpointManager();
        bool any = false;
        manager.WithGuestValuesStable([&] {
            const u32 limit = std::min(count, NativeSyncpoints);
            for (u32 id=0; id<limit; ++id) {
                const u64 value = manager.GetNativeGuestSyncpointValue(id);
                const u64 address = ro_address + ValuesOffset + u64{id} * 8;
                if (memory->Read64(address) != value) {
                    memory->Write64(address, value);
                    any = true;
                }
                if (changed && polled_values[id] != value)
                    (*changed)[id / 64] |= u64{1} << (id % 64);
                polled_values[id] = value;
            }
        });
        return any;
    }
    void Poll() {
        if (!memory || stopped.load(std::memory_order_acquire) || !events[1]) return;
        const u32 words = (count + 63) / 64;
        std::array<u64, 0x40> armed{};
        for (u32 i=0; i<words && i<armed.size(); ++i)
            armed[i] = memory->Read64(rw_address + RwBitsOffset + u64{i} * 8);
        std::array<u64, 0x40> changed{};
        UpdateValues(&changed);
        bool acked=false;
        for (u32 i=0; i<words && i<armed.size(); ++i) {
            const u64 address = ro_address + RoBitsOffset + u64{i} * 8;
            if (memory->Read64(address) != armed[i]) {
                memory->Write64(address, armed[i]);
                acked=true;
            }
            if ((armed[i] & changed[i]) != 0) acked=true;
        }
        memory->Write64(ro_address + RoSummaryOffset,
                        memory->Read64(rw_address + RwSummaryOffset));
        if (acked) events[1]->Signal(system.Kernel());
    }
    void Install() {
        stopped.store(false, std::memory_order_release);
        std::weak_ptr<NativeSyncptState> weak = shared_from_this();
        system.Host1x().GetSyncpointManager().SetGuestMirror(
            [weak](u32 id,u64 value) {
                if (auto self=weak.lock();
                    self && !self->stopped.load(std::memory_order_acquire) &&
                    self->memory && id<std::min(self->count,NativeSyncpoints)) {
                    self->memory->Write64(self->ro_address + ValuesOffset + u64{id}*8, value);
                }
            });
        if (!poll) {
            poll=Core::Timing::CreateEvent("nx2:gsv:SyncptPoll",
                [weak](s64,std::chrono::nanoseconds)->std::optional<std::chrono::nanoseconds>{
                    if (auto self=weak.lock()) self->Poll();
                    return std::nullopt;
                });
            system.CoreTiming().ScheduleLoopingEvent(PollInterval,PollInterval,poll);
        }
    }
    Core::System& system;
    Kernel::KProcess* process;
    KernelHelpers::ServiceContext context;
    std::array<Kernel::KEvent*,2> events{};
    std::array<Kernel::KTransferMemory*,2> transfer_backings{};
    Core::Memory::Memory* memory{};
    u64 rw_address{};
    u64 ro_address{};
    u32 count{};
    std::array<u64,NativeSyncpoints> polled_values{};
    std::shared_ptr<Core::Timing::EventType> poll;
    std::atomic<bool> stopped{false};
};

// VI2 uses the actual VI compositor; a frame is acknowledged only when
// Nvnflinger QueueBuffer accepts a real, process-owned NVMap GraphicBuffer.
class IVi2Session final : public ServiceFramework<IVi2Session> {
    static constexpr u64 Default = 0x00746c7561666564ULL;
    struct Client {
        u64 token{};
        u32 signals{};
        u32 release_bit{};
        u32 available_bit{};
        std::optional<u32> release_counter;
        GraphicsSupervisorProtocol::Vi2ReleaseLedger releases;
        std::array<float,3> output_levels{};
        bool output_levels_set{};
        std::optional<u64> display;
        std::optional<u64> layer;
        u64 available{0x7fff};
        std::array<std::optional<s32>,15> queued{};
        // Publish VI2 history only when the compositor releases a frame.
        std::array<u8,15> recorders{};
        std::array<u32,15> images{};
        std::array<std::shared_ptr<Nvidia::Module>,15> queued_modules{};
        // Retain buffer pins through the real producer's Free->DetachNext
        // transition, and until its returned release fence is satisfied.
        std::array<std::shared_ptr<android::GraphicBuffer>,15> retained{};
        std::array<std::optional<android::Fence>,15> release_fences{};
        std::shared_ptr<android::BufferQueueProducer> producer;
        // Presentation dependencies belong to this client, not the VI2 session:
        // separate producer channels must never wait for each other's fences.
        u32 previous_present_fence_id{~u32{0}};
        u32 previous_present_fence_value{};
        // player1..player3 bindings use detached GameShare displays, not a
        // compositor layer of the host default display.
        std::optional<size_t> player_display;
    };
public:
    IVi2Session(Core::System& sys, std::shared_ptr<IGraphicsSupervisor> owner, u64 aruid)
        : ServiceFramework{sys,"IVi2Session"}, m_owner{std::move(owner)},
          m_aruid{aruid}, m_context{sys,"NativeVi2"} {
        static const FunctionInfo f[]{
            {0,&IVi2Session::Handshake,"Handshake"},
            {1,&IVi2Session::Limit,"GetNotificationLimit"},
            {3,&IVi2Session::Limit,"GetSessionLimit"},
            {5,&IVi2Session::Limit,"GetRequestGroupLimit"},
            {53,&IVi2Session::GetRecordedTimestamps,"GetRecordedTimestamps"},
            {11,&IVi2Session::Event,"GetNotificationEvent"},
            {21,&IVi2Session::Notifications,"GetNotifications"},
            // NVN2 waits on command 32 before its first GPU submission.
            // These are independent 60Hz vblank events, not the 11 notification.
            {31,&IVi2Session::VsyncEvent,"GetVsyncEvent"},
            {32,&IVi2Session::VsyncEvent,"GetDisplayVsyncEvent"},
            {261,&IVi2Session::ConfigureNativeDisplayEvent,"BindDisplayVsyncEvent"},
            {262,&IVi2Session::ConfigureNativeDisplayEvent,"UnbindDisplayVsyncEvent"},
            {263,&IVi2Session::ConfigureNativeDisplayEvent,"BindDisplayRefreshRateEvent"},
            {264,&IVi2Session::ConfigureNativeDisplayEvent,"UnbindDisplayRefreshRateEvent"},
            {265,&IVi2Session::ConfigureNativeDisplayEvent,"BindDisplayHdrStatusEvent"},
            {266,&IVi2Session::ConfigureNativeDisplayEvent,"UnbindDisplayHdrStatusEvent"},
            {267,&IVi2Session::ConfigureNativeDisplayEvent,"BindDisplayHdrPaperWhiteEvent"},
            {268,&IVi2Session::ConfigureNativeDisplayEvent,"UnbindDisplayHdrPaperWhiteEvent"},
            {269,&IVi2Session::ConfigureNativeDisplayEvent,"BindDisplayBufferMaxResolutionEvent"},
            {270,&IVi2Session::ConfigureNativeDisplayEvent,"UnbindDisplayBufferMaxResolutionEvent"},
            {271,&IVi2Session::ConfigureNativeDisplayEvent,"BindDisplayModeCapabilityEvent"},
            {272,&IVi2Session::ConfigureNativeDisplayEvent,"UnbindDisplayModeCapabilityEvent"},
            // Observed NVN2 VI2 request-group/display polling controls.
            // The upstream NX2 service acknowledges these without changing
            // display/producer state. Keep other unknown IDs fail-closed.
            {51,&IVi2Session::AcknowledgeDisplayPoll,"ConfigureRequestGroups"},
            {103,&IVi2Session::QueryRefreshRate,"QueryDisplayRefreshRate"},
            {104,&IVi2Session::QueryHdrStatus,"QueryDisplayHdrStatus"},
            {105,&IVi2Session::QueryPaperWhite,"QueryDisplayHdrPaperWhite"},
            {101,&IVi2Session::Open,"OpenDisplay"},
            {102,&IVi2Session::Close,"CloseDisplay"},
            {201,&IVi2Session::Register,"RegisterClientState"},
            {202,&IVi2Session::Unregister,"UnregisterClientState"},
            {212,&IVi2Session::Availability,"GetClientAvailability"},
            {229,&IVi2Session::Present,"PresentClientBuffer"},
            {228,&IVi2Session::Cancel,"CancelClientBuffer"},
            {251,&IVi2Session::Bind,"BindClientDisplay"},
            {252,&IVi2Session::Unbind,"UnbindClientDisplay"},
            {351,&IVi2Session::Encoding,"SetClientOutputEncoding"},
            {352,&IVi2Session::OutputLevels,"SetClientOutputLevels"},
            {111,&IVi2Session::OpenEndpoint,"OpenEndpoint"},
            {112,&IVi2Session::CloseEndpoint,"CloseEndpoint"},
            {106,&IVi2Session::MaxResolution,"GetBufferMaxResolution"},
            // Lichii's S2 VI2 table also exposes these firmware command IDs
            // as zero-reply stubs. Keep them *explicit* for structural parity,
            // but do not claim success without an ABI/effect contract.
            {13,&IVi2Session::Unsupported,"Unknown13"},
            {107,&IVi2Session::QueryDisplayModeCapability,"GetDisplayModeCapability"},
            {108,&IVi2Session::Unsupported,"Unknown108"},
            {113,&IVi2Session::Unsupported,"Unknown113"},
            {230,&IVi2Session::Unsupported,"Unknown230"},
            {231,&IVi2Session::Unsupported,"Unknown231"},
            {232,&IVi2Session::Unsupported,"Unknown232"},
            {301,&IVi2Session::SetRefreshRateCapability,"SetDisplayRefreshRateCapability"},
            {302,&IVi2Session::Unsupported,"Unknown302"},
            {353,&IVi2Session::Unsupported,"Unknown353"},
            {354,&IVi2Session::QueryRefreshRateBits,"GetDisplayRefreshRateBits"},
            {355,&IVi2Session::Unsupported,"Unknown355"},
            {356,&IVi2Session::Unsupported,"Unknown356"},
            {358,&IVi2Session::Unsupported,"Unknown358"},
            {359,&IVi2Session::Unsupported,"Unknown359"},
        };
        RegisterHandlersTipc(f);
    }
    ~IVi2Session() override {
        CancelPresentFenceWait();
        if (m_present_wait_event) m_context.CloseEvent(m_present_wait_event);
        // A release callback holds a temporary strong reference to this
        // session. Its final release can run this destructor on CoreTiming
        // itself, while Advance owns its non-recursive advance_lock.
        // Never join that clock from here. The weak poll cannot acquire a
        // session once destruction begins; the vsync callback only retains
        // its shared state, whose event list is drained under the same mutex.
        if (m_poll) system.CoreTiming().UnscheduleEvent(
            m_poll, Core::Timing::UnscheduleEventType::NoWait);
        if (m_vsync_timer) system.CoreTiming().UnscheduleEvent(
            m_vsync_timer, Core::Timing::UnscheduleEventType::NoWait);
        {
            const std::scoped_lock lock{m_vsync->mutex};
            m_vsync->events.clear();
        }
        for (auto* event : m_vsync_events) m_context.CloseEvent(event);
        if (m_vi) {
            for (auto& c:m_clients)
                if (c.layer) m_vi->GetContainer()->DestroyManagedLayer(*c.layer);
            if (m_display) m_vi->CloseDisplay(*m_display);
        }
        // A session destroyed with in-flight images cannot recycle its
        // counter or announce fake completion. Clean clients return the ID;
        // abnormal teardown quarantines it until Host1x is destroyed.
        for (auto& c : m_clients) {
            if (c.release_counter &&
                std::ranges::none_of(c.queued, [](auto x) { return x.has_value(); }))
                system.Host1x().GetSyncpointManager().FreeNativeDisplayRelease(*c.release_counter);
        }
        m_context.CloseEvent(m_event);
    }
    Result HandleSyncRequest(Kernel::KServerSession& session,HLERequestContext& ctx) override {
#ifdef PS5_NATIVE
        if (ctx.IsTipc()) {
            static std::atomic<unsigned> calls{0};
            const auto n = calls.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 48 || (n & (n - 1)) == 0)
                std::fprintf(stderr, "EDEN_NS2_IPC owner=vi2 cmd=%u known=%u count=%u\n",
                             static_cast<unsigned>(ctx.GetCommand()),
                             static_cast<unsigned>(handlers_tipc.contains(ctx.GetCommand())), n);
        }
#endif
        if (!ctx.IsTipc() || handlers_tipc.contains(ctx.GetCommand()))
            return ServiceFrameworkBase::HandleSyncRequest(session,ctx);
        const auto guard=LockService();
        InvokeRequestTipc(ctx);
        IPC::ResponseBuilder rb{ctx,2}; rb.Push(Kernel::ResultNotImplemented.raw);
        return system.IsPoweredOn()?ctx.WriteToOutgoingCommandBuffer():ResultSuccess;
    }
private:
    void CancelPresentFenceWait() {
        if (m_present_wait_handle == 0) return;
        system.Host1x().GetSyncpointManager().DeregisterGuestAction(
            m_present_wait_syncpoint, m_present_wait_handle);
        m_present_wait_handle = 0;
        m_present_wait_syncpoint =
            Tegra::Host1x::SyncpointManager::NUM_MAX_SYNCPOINTS;
    }

    // Present must protect guest frame-owned memory without encoding title
    // IDs. Wait for the current GPU fence while all parked channels have a
    // backend GPU producer. If a native acquire has no GPU producer in flight,
    // the guest CPU may be the producer and cannot run until Present returns:
    // escape that current-frame wait after a short grace period. The caller
    // then waits the previous frame instead, keeping at most one frame ahead.
    bool WaitForPresentFence(
        u32 fence_id, u32 fence_value, bool escape_cpu_dependency) {
        auto& syncpoints = system.Host1x().GetSyncpointManager();
        if (fence_id >= Tegra::Host1x::SyncpointManager::NUM_MAX_SYNCPOINTS ||
            syncpoints.IsReadyGuest(fence_id, fence_value)) {
            return true;
        }
        if (!m_present_wait_event) {
            try {
                m_present_wait_event =
                    m_context.CreateEvent("nx2:vi2 present fence");
            } catch (const std::bad_alloc&) {
                return false;
            }
            if (!m_present_wait_event) return false;
        }

        CancelPresentFenceWait();
        m_present_wait_event->Clear(kernel);
        m_present_wait_syncpoint = fence_id;
        m_present_wait_handle = syncpoints.RegisterGuestAction(
            fence_id, fence_value,
            [event = m_present_wait_event, kernel_ptr = &kernel] {
                event->Signal(*kernel_ptr);
            });
        SCOPE_EXIT { CancelPresentFenceWait(); };

        if (syncpoints.IsReadyGuest(fence_id, fence_value)) return true;
        Kernel::KSynchronizationObject* event =
            &m_present_wait_event->GetReadableEvent();
        const auto start = std::chrono::steady_clock::now();
        const auto cpu_escape = start + std::chrono::milliseconds{3};
        const auto deadline = start + std::chrono::seconds{4};
        while (!syncpoints.IsReadyGuest(fence_id, fence_value) &&
               system.IsPoweredOn() &&
               std::chrono::steady_clock::now() < deadline) {
            if (escape_cpu_dependency &&
                std::chrono::steady_clock::now() >= cpu_escape &&
                system.GPU().HasCpuBlockedNativeChannels()) {
#ifdef PS5_NATIVE
                static std::atomic<u32> escapes{};
                const auto n = escapes.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 16 || (n & (n - 1)) == 0)
                    std::fprintf(stderr,
                        "EDEN_NS2_PRESENT_ESCAPE count=%u fence=%u value=%u\n",
                        n, fence_id, fence_value);
#endif
                return false;
            }
            s32 index = -1;
            // Current-frame waits need to notice a CPU dependency promptly;
            // previous-frame waits can use the same bounded poll without
            // spinning a host core.
            const auto timeout =
                kernel.HardwareTimer().GetTick() + 1'000'000;
            const Result result =
                Kernel::KSynchronizationObject::Wait(
                    kernel, &index, &event, 1, timeout);
            if (result == Kernel::ResultTerminationRequested) break;
        }
        return syncpoints.IsReadyGuest(fence_id, fence_value);
    }

    void Unsupported(HLERequestContext& ctx) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultNotImplemented.raw);
    }
    void Handshake(HLERequestContext& ctx) {
        // NS2 SDK VI2 initialization requires the exact incoming u64 token
        // to be echoed. The raw TIPC reply clears the request command buffer,
        // so preserve its words before constructing the reply.
        const auto* packet = ctx.CommandBuffer();
        const u32 token_lo = packet[2];
        const u32 token_hi = packet[3];
        NativeTipcReplyWords(ctx, {token_lo, token_hi});
    }
    static u64 W(const u32* p,size_t i) {return u64{p[i]}|(u64{p[i+1]}<<32);}
    Client* Find(u64 id) {
        if (!id) return nullptr;
        const auto it=std::ranges::find(m_clients,id,&Client::token);
        return it==m_clients.end()?nullptr:std::addressof(*it);
    }
    // "player1".."player3" name the detached GameShare displays. The low
    // six bytes spell "player", byte 6 holds '1'..'3' and byte 7 is zero.
    static std::optional<size_t> PlayerDisplayIndex(u64 name) {
        if ((name & 0xffffffffffffULL) != 0x726579616c70ULL || (name >> 56) != 0)
            return std::nullopt;
        const u32 player = (name >> 48) & 0xff;
        if (player < '1' || player > '3') return std::nullopt;
        return player - '1';
    }
    void Signal(u32 bit) {
        if (bit>=1024)return;
        m_notes[bit/32]|=1U<<(bit%32);
        if(m_event)m_event->Signal(kernel);
    }
    // Validate native TIPC request shape, display identity and live VI
    // session. A bare success would leave stale guest message-buffer words
    // as HDR or output-mode data, producing invalid GPU color constants.
    Result ValidateDisplayStatus(HLERequestContext& ctx, u32 command) const {
        const auto* packet = ctx.CommandBuffer();
        if (!GraphicsSupervisorProtocol::IsDefaultVi2DisplayQuery(
                packet[0], packet[1], W(packet, 2), command))
            return Kernel::ResultInvalidCombination;
        return m_display && m_vi ? ResultSuccess : Kernel::ResultInvalidState;
    }
    void AcknowledgeDisplayPoll(HLERequestContext& ctx) {
        // Only the request-group configure command 51 has no output payload.
        // Unknown commands still fail through the TIPC NotImplemented path.
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess.raw);
    }
    void QueryRefreshRate(HLERequestContext& ctx) {
        const Result result = ValidateDisplayStatus(ctx, 103);
        IPC::ResponseBuilder rb{ctx, 4};
        rb.Push(result.raw);
        rb.Push<u32>(result.IsSuccess()
                          ? GraphicsSupervisorProtocol::Vi2NominalRefreshRateHz : 0);
        rb.Push<u32>(0); // SDK's refresh-rate capability boolean.
    }
    // ScarletNX gsv.swipc: mode capabilities are three u64 bit sets;
    // current refresh is a rate bit, NOT the numeric Hz value of cmd103.
    // The existing Encore display scheduler is fixed at 60 Hz / SDR.
    void QueryDisplayModeCapability(HLERequestContext& ctx) {
        const Result result = ValidateDisplayStatus(ctx, 107);
        IPC::ResponseBuilder rb{ctx, 8};
        rb.Push(result.raw);
        rb.Push<u64>(result.IsSuccess() ? GraphicsSupervisorProtocol::Vi2SupportedRateBits : 0);
        rb.Push<u64>(result.IsSuccess() ? GraphicsSupervisorProtocol::Vi2SdrOutputFormat : 0);
        rb.Push<u64>(0); // No secondary rate modes.
    }
    void QueryRefreshRateBits(HLERequestContext& ctx) {
        const Result result = ValidateDisplayStatus(ctx, 354);
        IPC::ResponseBuilder rb{ctx, 4};
        rb.Push(result.raw);
        rb.Push<u64>(result.IsSuccess() ? GraphicsSupervisorProtocol::Vi2SupportedRateBits : 0);
    }
    void SetRefreshRateCapability(HLERequestContext& ctx) {
        const auto* p = ctx.CommandBuffer();
        Result result = Kernel::ResultInvalidCombination;
        if (GraphicsSupervisorProtocol::IsDefaultVi2RefreshRateSelection(
                p[0], p[1], W(p, 2), W(p, 6))) {
            result = m_display && m_vi ? ResultSuccess : Kernel::ResultInvalidState;
            // The SDK can request a rate the display does not offer.
            // Like ScarletNX's fixed-60Hz backend, only offered rates take
            // effect and 60 Hz remains enabled. No refresh-change event
            // is emitted when the effective rate has not changed.
        }
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
    }
    void QueryHdrStatus(HLERequestContext& ctx) {
        const Result result = ValidateDisplayStatus(ctx, 104);
        IPC::ResponseBuilder rb{ctx, 5};
        rb.Push(result.raw);
        rb.Push<u64>(result.IsSuccess()
                          ? GraphicsSupervisorProtocol::Vi2SdrOutputFormat : 0);
        rb.Push<u32>(result.IsSuccess()
                          ? GraphicsSupervisorProtocol::Vi2SdrPeakNits : 0);
    }
    void QueryPaperWhite(HLERequestContext& ctx) {
        const Result result = ValidateDisplayStatus(ctx, 105);
        IPC::ResponseBuilder rb{ctx, 3};
        rb.Push(result.raw);
        rb.Push<u32>(result.IsSuccess()
                          ? GraphicsSupervisorProtocol::Vi2SdrPaperWhiteNits : 0);
    }
    // RegisterClientState owns a 32-bit notification slot ledger. Index zero
    // is reserved by libounce; advertise only the real 1..31 capacity.
    static constexpr u32 Vi2NotificationLimit = 31;
    void Limit(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();
        const u32 command = ctx.GetCommand();
        const Result result = (command == 1 || command == 3 || command == 5) &&
                              p[0] == 16 + command && p[1] == 0
            ? ResultSuccess : Kernel::ResultInvalidCombination;
        // libounce 9382b1ec reserves index zero and allocates one display
        // notification plus two layer notifications from command 1's limit.
        // A limit of one prevents that layer from being created at all.
        // libounce VI2 command 3 returns the inclusive maximum event slot,
        // not a display count (the latter was only guessed upstream).
        // Advertise the actual 31/32 event registry; command 5 is separate.
        const u32 available = command == 1 ? Vi2NotificationLimit :
                              command == 3 ? static_cast<u32>(m_native_events.size() - 1) :
                              command == 5 ? 7u : 0u;
        IPC::ResponseBuilder rb{ctx, 3};
        rb.Push(result.raw);
        rb.Push<u32>(result.IsSuccess() ? available : 0u);
    }
    void GetRecordedTimestamps(HLERequestContext& ctx) {
        // Lichii nx2 VI2 53: B output, u32 recorder, u64 checkpoints,
        // u64 maximum count. Pending until a real compositor release.
        const auto* p = ctx.CommandBuffer();
        const u32 recorder = p[5];
        const u64 checkpoints = W(p, 6) & 0x1f;
        const u64 max_count = W(p, 8);
        if (recorder >= m_recorded_ticks.size() || !m_recorded_ticks[recorder]) {
            NativeTipcReplyWords(ctx, {0, 0, 1});
            return;
        }
        std::array<u64, 5> ticks{};
        std::size_t count = 0;
        for (u32 bit = 0; bit < 5 && count < max_count; ++bit) {
            if (checkpoints & (u64{1} << bit))
                ticks[count++] = *m_recorded_ticks[recorder];
        }
        const std::size_t requested = std::min(
            count * sizeof(u64), ctx.GetWriteBufferSize(0));
        const std::size_t written = ctx.WriteBufferB(ticks.data(), requested, 0);
        NativeTipcReplyWords(ctx, {static_cast<u32>(written), 0, 0});
    }
    void Event(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();
        Result result=Kernel::ResultInvalidCombination;
        // libounce sends the negotiated notification limit as ONE word and
        // reads a MOVE handle. The commercial two-word request reviewed in
        // Lichii/EglantinePS5 expects COPY. Distinguish the wire contract,
        // not program IDs, and preserve the existing legacy reply.
        const bool move_reply = p[0] == 0x1b && p[1] == 1 &&
                                p[2] == Vi2NotificationLimit;
        if (p[0] == 0x1b) {
            if(!m_event)m_event=m_context.CreateEvent("Vi2Notify");
            result=m_event?ResultSuccess:Kernel::ResultOutOfResource;
            if(m_event&&std::ranges::any_of(m_notes,[](u32 note){return note!=0;}))
                m_event->Signal(kernel);
        }
        if (result.IsSuccess() && move_reply) {
            auto& readable = m_event->GetReadableEvent();
            if (readable.Open(kernel)) {
                // Outgoing MOVE owns an independent reference. The service
                // retains its original readable side for subsequent replies.
                try {
                    IPC::ResponseBuilder rb{ctx,2,0,1};
                    rb.Push(result.raw);
                    rb.PushMoveObjects(ctx,readable);
                    m_move_event_reply = true;
                    return;
                } catch (const std::bad_alloc&) {
                    readable.Close(kernel);
                    result = Kernel::ResultOutOfResource;
                } catch (...) {
                    readable.Close(kernel);
                    throw;
                }
            } else {
                result = Kernel::ResultInvalidState;
            }
        }
        if (result.IsSuccess()) {
            IPC::ResponseBuilder rb{ctx,2,1,0};
            rb.Push(result.raw);
            rb.PushCopyObjects(ctx,m_event->GetReadableEvent());
            m_move_event_reply = false;
        } else {
            IPC::ResponseBuilder rb{ctx,2};
            rb.Push(result.raw);
        }
    }
    void VsyncEvent(HLERequestContext& ctx) {
        // 31(u32 slot) creates/returns an indexed native event. 32(u32 slot,
        // COPY handle) duplicates that SAME event, not another vblank source.
        // Guests can wait on its handle before the first GPU submission.
        const auto* packet = ctx.CommandBuffer();
        const u32 command = ctx.GetCommand();
        const auto slot = GraphicsSupervisorProtocol::DecodeVi2NativeEventSlot(
            std::span<const u32>{packet, IPC::COMMAND_BUFFER_LENGTH}, command);
        Result status = Kernel::ResultInvalidCombination;
        if (slot && command == 32 &&
            packet[3] != ctx.GetCopyHandle(0)) {
            status = Kernel::ResultInvalidHandle;
        } else if (slot) {
            status = ResultSuccess;
        }
        if (status.IsError()) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(status.raw);
            return;
        }
        // libounce 9382b1ec uses MOVE for 31 as well as 11. Preserve the
        // commercial COPY contract and command 32 duplication. The successful
        // notification negotiation determines the session's event reply dialect.
        const auto reply_event = [&](Kernel::KEvent* target) {
            auto& readable = target->GetReadableEvent();
            if (command == 31 && m_move_event_reply) {
                Result result = Kernel::ResultInvalidState;
                if (readable.Open(kernel)) {
                    try {
                        IPC::ResponseBuilder rb{ctx, 2, 0, 1};
                        rb.Push(ResultSuccess.raw);
                        rb.PushMoveObjects(ctx, readable);
                        return;
                    } catch (const std::bad_alloc&) {
                        readable.Close(kernel);
                        result = Kernel::ResultOutOfResource;
                    } catch (...) {
                        readable.Close(kernel);
                        throw;
                    }
                }
                IPC::ResponseBuilder rb{ctx, 2};
                rb.Push(result.raw);
                return;
            }
            IPC::ResponseBuilder rb{ctx, 2, 1, 0};
            rb.Push(ResultSuccess.raw);
            rb.PushCopyObjects(ctx, readable);
        };
        auto* event = m_native_events[*slot];
        if (event) {
            reply_event(event);
            return;
        }
        // Reserve the owners and the callback list BEFORE creating a kernel
        // event. Neither registry can allocate after publishing the pointer.
        try {
            m_vsync_events.reserve(GraphicsSupervisorProtocol::RequestGroupCount);
            const std::scoped_lock lock{m_vsync->mutex};
            m_vsync->events.reserve(GraphicsSupervisorProtocol::RequestGroupCount);
        } catch (const std::bad_alloc&) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultOutOfResource.raw);
            return;
        }
        try {
            event = m_context.CreateEvent("NativeVi2Vsync");
        } catch (const std::bad_alloc&) {
            event = nullptr;
        }
        if (!event) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultOutOfResource.raw);
            return;
        }
        m_vsync_events.push_back(event);
        {
            const std::scoped_lock lock{m_vsync->mutex};
            m_vsync->events.push_back(event);
        }
        if (!m_vsync_timer) {
            try {
                auto state = m_vsync;
                auto& event_kernel = system.Kernel();
                auto new_timer = Core::Timing::CreateEvent(
                    "NativeVi2Vsync60Hz",
                    [state, &event_kernel](
                        s64, std::chrono::nanoseconds)
                        -> std::optional<std::chrono::nanoseconds> {
                        const std::scoped_lock lock{state->mutex};
                        for (auto* target : state->events)
                            target->Signal(event_kernel);
                        return std::nullopt;
                    });
                constexpr std::chrono::nanoseconds period{16'666'667};
                system.CoreTiming().ScheduleLoopingEvent(
                    period, period, new_timer);
                m_vsync_timer = std::move(new_timer);
            } catch (const std::bad_alloc&) {
                {
                    const std::scoped_lock lock{m_vsync->mutex};
                    m_vsync->events.pop_back();
                }
                m_vsync_events.pop_back();
                m_context.CloseEvent(event);
                IPC::ResponseBuilder rb{ctx, 2};
                rb.Push(Kernel::ResultOutOfResource.raw);
                return;
            }
        }
        // Assign the stable indexed identity after every fallible operation.
        m_native_events[*slot] = event;
        reply_event(event);
    }
    void ConfigureNativeDisplayEvent(HLERequestContext& ctx) {
        const u32 command = ctx.GetCommand();
        const auto request = GraphicsSupervisorProtocol::DecodeVi2DisplayEventBinding(
            std::span<const u32>{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH},
            command);
        Result result = Kernel::ResultInvalidCombination;
        if (request && request->display_name == Default &&
            request->value < m_native_events.size()) {
            auto* event = m_native_events[request->value];
            result = Kernel::ResultInvalidState;
            if (event) {
                {
                    // CoreTiming reads only this list; bind/unbind under the
                    // SAME lock as its callback and the VI2 session teardown.
                    const std::scoped_lock lock{m_vsync->mutex};
                    auto& active = m_vsync->events;
                    if (command == 261) {
                        if (std::find(active.begin(), active.end(), event) ==
                            active.end())
                            active.push_back(event); // reserved at event creation
                    } else {
                        std::erase(active, event);
                    }
                }
                // Display capabilities are static in Encore. Signal a
                // change binding exactly once so the SDK can re-query,
                // but do not turn refresh/HDR status into 60Hz events.
                if (command >= 263 && (command & 1))
                    event->Signal(kernel);
                result = ResultSuccess;
            }
        }
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
    }
    void Notifications(HLERequestContext& ctx) {
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
        std::fputs("EDEN_HOST_FRAME stage=vi2_notifications_enter\n", stderr);
#endif
        Result result=Kernel::ResultInvalidSize;
        if(ctx.GetWriteBufferSize()>=sizeof(m_notes)){
            ctx.WriteBuffer(m_notes);m_notes.fill(0);
            if(m_event)m_event->Clear(kernel);result=ResultSuccess;
        }
        IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
    }
    void Open(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();
        Result result=Kernel::ResultInvalidCombination;
        // Command 101 carries the display name and its notification index,
        // not a fixed flag (libounce vi2OpenDisplay / vi2CloseDisplay).
        // player1..player3 open detached GameShare displays that do not own
        // the host default display. Keep ownership distinct from layer
        // notification indices.
        if(p[0]==0x75&&p[1]==3){
            const u64 name=W(p,2);
            if(const auto player=PlayerDisplayIndex(name)){
                const u32 note=p[4];
                if(note<m_notes.size()*32){
                    result=m_player_refs[*player]<1024?ResultSuccess:Kernel::ResultOutOfResource;
                    if(result.IsSuccess()){
                        m_player_notes[*player]=note;
                        ++m_player_refs[*player];
                    }
                }
            }else if(name==Default&&p[4]>0&&p[4]<=Vi2NotificationLimit){
                const u32 bit=1U<<p[4];
                result=Kernel::ResultInvalidState;
                if(!m_display && !(m_slots&bit)){
                    auto root=system.ServiceManager().GetService<VI::IManagerRootService>("vi:m",true);
                    if(root)result=root->GetDisplayService(&m_vi,VI::Policy::Compositor);
                    if(result.IsSuccess()&&m_vi) {
                        u64 id{};result=m_vi->OpenDefaultDisplay(&id);
                        if(result.IsSuccess()){
                            m_display=id;
                            m_display_notification=p[4];
                            m_slots|=bit;
                        }
                    }else if(result.IsSuccess())result=Kernel::ResultInvalidState;
                }else if(m_display&&m_display_notification==p[4]&&m_refs<1024)result=ResultSuccess;
                if(result.IsSuccess())++m_refs;
            }
        }
        IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
    }
    void Close(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();
        Result result=Kernel::ResultInvalidCombination;
        if(p[0]==0x76&&p[1]==2){
            const u64 name=W(p,2);
            if(const auto player=PlayerDisplayIndex(name)){
                result=Kernel::ResultNotFound;
                if(m_player_refs[*player]){
                    --m_player_refs[*player];
                    result=ResultSuccess;
                    if(!m_player_refs[*player])Signal(m_player_notes[*player]);
                }
            }else if(name==Default){
                result=Kernel::ResultNotFound;
                if(m_display&&m_vi&&m_refs&&m_display_notification){
                    result=ResultSuccess;
                    if(m_refs==1){
                        result=m_vi->CloseDisplay(*m_display);
                        if(result.IsSuccess())m_display.reset();
                    }
                    if(result.IsSuccess()){
                        // The client waits on this exact index after command
                        // 102; a successful reply alone never completes close.
                        const u32 index=*m_display_notification;
                        --m_refs;
                        if(!m_refs){
                            m_slots&=~(1U<<index);
                            m_display_notification.reset();
                        }
                        Signal(index);
                    }
                }
            }
        }
        IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
    }
    void Register(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();
        Result result=Kernel::ResultInvalidCombination;
        const u64 id=W(p,2);
        if(p[0]==0xd9&&p[1]==4&&id&&p[4]<32&&p[5]<32&&p[4]!=p[5]){
            const u32 slots=(1U<<p[4])|(1U<<p[5]);
            result=Kernel::ResultInvalidState;
            if(!Find(id)&&!(m_slots&slots)){
                result=Kernel::ResultOutOfResource;
                auto it=std::ranges::find(m_clients,u64{0},&Client::token);
                if(it!=m_clients.end()){
                    auto& syncpoints=system.Host1x().GetSyncpointManager();
                    if (const auto counter=syncpoints.TryAllocateNativeDisplayRelease()) {
                        it->release_counter=counter;
                        it->releases.last_issued=syncpoints.GetNativeGuestSyncpointValue(*counter);
                        it->token=id;it->signals=slots;
                        it->release_bit=p[4];it->available_bit=p[5];
                        m_slots|=slots;result=ResultSuccess;
                    }
                }
            }
        }
#ifndef PS5_NATIVE
        // VI2 command 201 can fail its inner TIPC ABI while NVDRV still
        // records a successful service transport. Capture the first failed
        // admission, not 60 seconds of uninformative compositor polling.
        if (result.IsFailure()) {
            static std::atomic_flag first_failure = ATOMIC_FLAG_INIT;
            if (!first_failure.test_and_set(std::memory_order_relaxed))
                LOG_WARNING(Service_NVDRV,
                            "EDEN_NS2_VI2_REGISTER_REJECT command={:#x} words={} "
                            "token={:#x} bits=({}, {}) owned={:#x} result={:#x}",
                            p[0], p[1], id, p[4], p[5], m_slots, result.raw);
        }
#endif
        IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
    }
    void Unregister(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();Result result=Kernel::ResultInvalidCombination;
        if(p[0]==0xda&&p[1]==2){
            Client* c=Find(W(p,2));result=Kernel::ResultNotFound;
            if(c){
                Release(true);
                result=Kernel::ResultBusy;
                if(std::ranges::none_of(c->queued,[](auto x){return x.has_value();})){
                    if(c->layer&&m_vi)m_vi->GetContainer()->DestroyManagedLayer(*c->layer);
                    Signal(c->release_bit);
                    for(auto& endpoint:m_endpoints)
                        if(endpoint==c->token)endpoint.reset();
                    if (c->release_counter)
                        system.Host1x().GetSyncpointManager().FreeNativeDisplayRelease(*c->release_counter);
                    m_slots&=~c->signals;*c={};result=ResultSuccess;
                }
            }
        }
        IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
    }
    void Bind(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();Result result=Kernel::ResultInvalidCombination;
        if(p[0]==0x10b&&p[1]==4){
            Client* c=Find(W(p,2));result=Kernel::ResultNotFound;
            const u64 name=W(p,4);
            if(c){
                if(const auto player=PlayerDisplayIndex(name)){
                    // Detached GameShare displays own no compositor layer.
                    // Destroy any layer already created for this client.
                    result=Kernel::ResultInvalidState;
                    if(m_player_refs[*player]&&!c->display){
                        result=ResultSuccess;
                        if(c->layer){
                            if(m_vi)result=m_vi->GetContainer()->DestroyManagedLayer(*c->layer);
                            else result=Kernel::ResultInvalidState;
                        }
                        if(result.IsSuccess()){
                            c->layer.reset();
                            c->display=name;
                            c->player_display=player;
                        }
                    }
                }else if(name==Default){
                    result=Kernel::ResultInvalidState;
                    if(m_display&&m_refs&&m_vi&&!c->display){
                        // VI2 212 can query availability before 251 binds the
                        // display. The first bind creates a real compositor layer;
                        // a later Unbind/Bind must reuse its still-owned layer.
                        // Never overwrite a live layer ID and leak the old one.
                        if(c->layer){
                            c->display=m_display;
                            c->player_display.reset();
                            result=ResultSuccess;
                        }else{
                            u64 layer{};
                            result=m_vi->GetContainer()->CreateManagedLayer(
                                &layer,*m_display,m_aruid);
                            if(result.IsSuccess()){
                                c->layer=layer;
                                c->display=m_display;
                                c->player_display.reset();
                            }
                        }
                    }
                }
            }
        }
#ifndef PS5_NATIVE
        if (result.IsFailure()) {
            static std::atomic_flag first_failure = ATOMIC_FLAG_INIT;
            if (!first_failure.test_and_set(std::memory_order_relaxed))
                LOG_WARNING(Service_NVDRV,
                            "EDEN_NS2_VI2_BIND_REJECT command={:#x} words={} "
                            "token={:#x} display={:#x} registered={} result={:#x}",
                            p[0], p[1], W(p,2), W(p,4),
                            static_cast<bool>(Find(W(p,2))), result.raw);
        }
#endif
        IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
    }
    void Unbind(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();Result result=Kernel::ResultInvalidCombination;
        if(p[0]==0x10c&&p[1]==2){
            Client* c=Find(W(p,2));result=Kernel::ResultNotFound;
            if(c&&c->display){
                c->display.reset();
                c->player_display.reset();
                result=ResultSuccess;
            }
        }
        IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
    }
    void Availability(HLERequestContext& ctx) {
        Release(true);
        const auto* p=ctx.CommandBuffer();Result result=Kernel::ResultInvalidCombination;
        u64 mask{};
        if(p[0]==0xe4&&p[1]==2){
            Client* c=Find(W(p,2));result=Kernel::ResultNotFound;
            if(c){
                // nn::vi::GetClientAvailability is valid immediately after
                // RegisterClientState (201), before BindClientDisplay (251).
                // Buffer availability belongs to the registered client; it
                // does not require a display, layer, NVMap or GPU submission.
                result=ResultSuccess;
                if(c->display&&m_vi&&!c->layer&&!c->player_display){
                    u64 layer{};
                    result=m_vi->GetContainer()->CreateManagedLayer(
                        &layer,*c->display,m_aruid);
                    if(result.IsSuccess())c->layer=layer;
                }
                if(result.IsSuccess())mask=c->available;
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
                std::fputs("EDEN_HOST_FRAME stage=vi2_availability_reply\n", stderr);
                // The aggregate reply count cannot distinguish free slots
                // from an empty mask. Sample the actual returned payload.
                static std::atomic<unsigned> samples{0};
                const unsigned sample = samples.fetch_add(1, std::memory_order_relaxed) + 1;
                if (sample <= 16 || (sample & (sample - 1)) == 0) {
                    std::fprintf(stderr,
                        "EDEN_HOST_VI2_AVAIL sample=%u token=%#llx mask=%#llx queued=%zu\n",
                        sample, static_cast<unsigned long long>(c->token),
                        static_cast<unsigned long long>(mask),
                        static_cast<std::size_t>(std::ranges::count_if(
                            c->queued, [](const auto& slot) { return slot.has_value(); })));
                }
#endif
            }
        }
#ifndef PS5_NATIVE
        // A transport-level "result=0" does not certify the TIPC command
        // payload. Distinguish invalid token, invalid word count and missing
        // registered client, using a single failure per Linux process.
        if (result.IsFailure()) {
            static std::atomic_flag first_failure = ATOMIC_FLAG_INIT;
            if (!first_failure.test_and_set(std::memory_order_relaxed))
                LOG_WARNING(Service_NVDRV,
                            "EDEN_NS2_VI2_AVAIL_REJECT command={:#x} words={} "
                            "token={:#x} registered={} clients={} result={:#x}",
                            p[0], p[1], W(p,2),
                            static_cast<bool>(Find(W(p,2))), m_clients.size(), result.raw);
        }
#endif
        IPC::ResponseBuilder rb{ctx,4};rb.Push(result.raw);rb.Push(mask);
    }
    void OutputLevels(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();
        Result result=Kernel::ResultInvalidCombination;
        if(p[0]==0x170&&p[1]==5){
            const auto client=Find(W(p,2));
            result=Kernel::ResultNotFound;
            if(client){
                std::array<float,3> values{};
                std::memcpy(values.data(),p+4,sizeof(values));
                result=Kernel::ResultInvalidCombination;
                if(std::ranges::all_of(values,[](float v){return std::isfinite(v);})&&
                    values[0]>=0.0f&&values[0]<=1.0f&&
                    values[1]>=0.0f&&values[1]<=1.0f&&values[2]>=0.0f){
                    client->output_levels=values;
                    client->output_levels_set=true;
                    result=ResultSuccess;
                }
            }
        }
        IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
    }
    static std::optional<size_t> EndpointSlot(u64 name, u64 layer) {
        if (name == Default && layer == Default) return 0;
        const auto player = PlayerDisplayIndex(name);
        if (player && (layer == name || layer == Default)) return 1 + *player;
        return std::nullopt;
    }
    void OpenEndpoint(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();
        Result result=Kernel::ResultInvalidCombination;
        if(p[0]==0x7f&&p[1]==6){
            const u64 token=W(p,6);
            if(const auto slot=EndpointSlot(W(p,2),W(p,4))){
                const auto client=Find(token);
                result=Kernel::ResultNotFound;
                if(client){
                    const bool bound=*slot==0
                        ? client->display==m_display&&m_display&&!client->player_display
                        : client->player_display==*slot-1&&m_player_refs[*slot-1];
                    if(bound){
                        result=Kernel::ResultInvalidState;
                        if(!m_endpoints[*slot]){
                            m_endpoints[*slot]=token;result=ResultSuccess;
                        }
                    }
                }
            }
        }
#ifdef PS5_NATIVE
        if(result.IsFailure()){
            static std::atomic<u32> rejected{0};
            const auto n=rejected.fetch_add(1,std::memory_order_relaxed)+1;
            if(n<=16||(n&(n-1))==0)
                std::fprintf(stderr,"EDEN_NS2_VI2_ENDPOINT_REJECT cmd=111 count=%u words=%08X,%08X,%08X,%08X,%08X,%08X,%08X,%08X result=%08X\n",
                    n,p[0],p[1],p[2],p[3],p[4],p[5],p[6],p[7],result.raw);
        }
#endif
        IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
    }
    void CloseEndpoint(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();
        Result result=Kernel::ResultInvalidCombination;
        if(p[0]==0x80&&p[1]==4){
            if(const auto slot=EndpointSlot(W(p,2),W(p,4))){
                result=Kernel::ResultNotFound;
                if(m_endpoints[*slot]){
                    m_endpoints[*slot].reset();result=ResultSuccess;
                }
            }
        }
#ifdef PS5_NATIVE
        if(result.IsFailure()){
            static std::atomic<u32> rejected{0};
            const auto n=rejected.fetch_add(1,std::memory_order_relaxed)+1;
            if(n<=16||(n&(n-1))==0)
                std::fprintf(stderr,"EDEN_NS2_VI2_ENDPOINT_REJECT cmd=112 count=%u words=%08X,%08X,%08X,%08X,%08X,%08X,%08X,%08X result=%08X\n",
                    n,p[0],p[1],p[2],p[3],p[4],p[5],p[6],p[7],result.raw);
        }
#endif
        IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
    }
    void MaxResolution(HLERequestContext& ctx) {
        // The SDK asks for the emulated Switch 2 display's maximum buffer
        // tier, not the PS5 output resolution. A hard-coded 720p mode made
        // 1080p/1440p guests silently select a reduced fallback pipeline.
        const auto* p = ctx.CommandBuffer();
        Result result = ValidateDisplayStatus(ctx, 106);
        u64 mode{};
        if (result.IsSuccess()) {
            s64 width{}, height{};
            result = m_vi->GetDisplayResolution(&width, &height, *m_display);
            if (result.IsSuccess()) {
                if (width > 0 && height > 0)
                    mode = GraphicsSupervisorProtocol::Vi2MaxResolutionMode(
                        Settings::IsDockedMode());
                else
                    result = Kernel::ResultNotImplemented;
            }
        }
        IPC::ResponseBuilder rb{ctx, 4};
        rb.Push(result.raw);
        rb.Push(mode);
    }
    void Encoding(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();Result result=Kernel::ResultInvalidCombination;
        if(p[0]==0x16f&&p[1]==4){
            result=Find(W(p,2))?Kernel::ResultNotImplemented:Kernel::ResultNotFound;
            if(result==Kernel::ResultNotImplemented&&W(p,4)==0x14)result=ResultSuccess;
        }
        IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
    }
    // Never park a VI2 service request behind producer buffer allocation:
    // the 1 ms CoreTiming release poll needs the same service lock to retire
    // those buffers and wake the guest. A busy producer is retried by that
    // poll; only a detached, fence-complete buffer becomes available.
    void Release(bool nonblocking) {
        for (auto& c : m_clients) {
            if (!c.producer) continue;
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
            if (std::ranges::any_of(c.queued, [](const auto& queued) { return queued.has_value(); })) {
                std::fputs("EDEN_HOST_FRAME stage=vi2_release_poll_pending\n", stderr);
            }
#endif
            // This Eden Nvnflinger version exposes DetachNextBuffer, not
            // upstream NS2's GetReleasedBufferFence/DetachReleasedBuffer.
            // Only Free buffers can be detached by that API.
            for (u32 tries=0;tries<c.queued.size();++tries) {
                std::shared_ptr<android::GraphicBuffer> buffer;
                android::Fence release_fence{};
                if (c.producer->DetachNextBuffer(&buffer,&release_fence,nonblocking)!=
                    android::Status::NoError) break;
                for (u32 slot=0;slot<c.queued.size();++slot) {
                    if (c.retained[slot] && c.retained[slot]==buffer) {
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
                        std::fputs("EDEN_HOST_FRAME stage=vi2_release_detached\n", stderr);
#endif
                        c.release_fences[slot]=release_fence;
                        break;
                    }
                }
            }
            if (!c.release_counter) continue;
            auto& release_syncpoints=system.Host1x().GetSyncpointManager();
            while (const auto oldest=c.releases.Oldest(
                       release_syncpoints.GetNativeGuestSyncpointValue(*c.release_counter))) {
                const u32 slot=*oldest;
                if (!c.queued[slot] || !c.release_fences[slot]) break;
                auto module=c.queued_modules[slot];
                if (!module) break;
                const auto& fence=*c.release_fences[slot];
                // A producer fence has four fixed syncpoint entries.
                // Reject an invalid reported count before indexing them;
                // retaining the queued image is safer than releasing its
                // NVMap backing while GPU work might still be outstanding.
                // Service::android::Fence::num_fences is u32, not signed:
                // testing < 0 was always false and emitted a native compiler
                // warning. Keep the original fail-closed release policy:
                // retain the NVMap image until its entire reported fence
                // array is known to fit and every syncpoint has expired.
                const std::size_t fence_count = fence.num_fences;
                if (fence_count > fence.fences.size()) break;
                bool done=true;
                for (std::size_t i=0;i<fence_count;++i) {
                    const auto& point=fence.fences[i];
                    if (point.id == -1) continue;
                    auto& syncpoints=module->GetContainer().GetSyncpointManager();
                    if (!syncpoints.IsSyncpointRetired(point.id,point.value)) {
                        done=false;break;
                    }
                }
                if (!done) break;
                // The oldest frame is detached and all of its fences have
                // retired. Publish exactly one ordered display release.
                release_syncpoints.IncrementNativeDisplayRelease(*c.release_counter);
                c.releases.Retire(slot);
                // Retire recorders only after a fence-complete producer release.
                const u32 recorder = c.recorders[slot];
                if (recorder > 0 && recorder <= m_recorded_ticks.size())
                    m_recorded_ticks[recorder - 1] = system.CoreTiming().GetClockTicks();
                c.recorders[slot] = 0;
                c.queued[slot].reset();
                c.images[slot]=0;
                c.queued_modules[slot].reset();
                c.release_fences[slot].reset();
                c.retained[slot].reset();
                c.available|=u64{1}<<slot;
                Signal(c.available_bit);
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
                std::fputs("EDEN_HOST_FRAME stage=vi2_release_available\n", stderr);
#endif
            }
        }
    }
    void Present(HLERequestContext& ctx) {
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
        std::fputs("EDEN_HOST_FRAME stage=vi2_present_enter\n", stderr);
#endif
        const auto* p=ctx.CommandBuffer();Result result=Kernel::ResultInvalidCombination;
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> present_trace{};
            const auto n = present_trace.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 8 || (n & (n - 1)) == 0)
                std::fprintf(stderr,
                    "EDEN_NS2_PRESENT count=%u args=%08X,%08X,%08X,%08X,%08X,%08X,%08X,%08X\n",
                    n, p[0], p[1], p[2], p[4], p[5], p[6], p[7], p[8]);
        }
#endif
        u64 mask{};
        std::array<u32,4> dependency{};
        if(p[0]==0xf5&&p[1]==24){
            Release(true);
            Client* c=Find(W(p,2));result=Kernel::ResultNotFound;
            if(c){
                const u32 slot=GraphicsSupervisorProtocol::DecodeBufferSlot(p[4]);
                result=c->player_display?Kernel::ResultNotImplemented:Kernel::ResultInvalidState;
                if(!c->player_display&&slot<15&&c->display&&c->layer&&!c->queued[slot]&&
                   c->release_counter&&c->releases.CanIssue(slot)){
                    const auto img=m_owner->GetPresentImage(p[5]);
                    result=Kernel::ResultNotFound;
                    if(img){
                        const auto& pref=img->layout;
                        const u32 width=(pref[2]&0xffffU)+1;
                        const u32 height=(pref[2]>>16)+1;
                        const u32 outw=(p[7]&0xffffU)+1;
                        const u32 outh=(p[7]>>16)+1;
                        result=Kernel::ResultNotImplemented;
                        // Native present word 8 is a flags field. Keep the reviewed
                        // base contract (3) fail-closed, while accepting the SDK's
                        // proven vertical-origin bit without any title-specific path.
                        constexpr u32 PresentBaseFlags = 3;
                        constexpr u32 PresentFlipVFlag = 1U << 18;
                        const u32 present_flags = p[8];
                        // GSV image format 1/4/5 denotes RGBA8/RGB10A2/RGBA16F.
                        // Preserve the admitted image's format all the way
                        // through BufferQueue -> NVDisp -> the renderer.
                        const bool supported_present_format =
                            pref[6] == 1 || pref[6] == 4 || pref[6] == 5;
#ifdef PS5_NATIVE
                        {
                            static std::atomic<u32> present_img{};
                            const auto n = present_img.fetch_add(1, std::memory_order_relaxed) + 1;
                            if (n <= 8 || (n & (n - 1)) == 0)
                                std::fprintf(stderr,
                                    "EDEN_NS2_PRESENT_IMG count=%u slot=%u p5=%u %ux%u out=%ux%u pref4=%u pref6=%u flags=%08X fmt_ok=%u p23=%08X p24=%08X p25=%08X\n",
                                    n, slot, p[5], width, height, outw, outh,
                                    pref[4], pref[6], present_flags,
                                    supported_present_format ? 1u : 0u,
                                    p[23], p[24], p[25]);
                        }
#endif
                        if(p[6]==0&&
                            (present_flags&~PresentFlipVFlag)==PresentBaseFlags&&
                            pref[4]==7&&supported_present_format&&
                            outw<=width&&outh<=height){
                            const u32 fence=~p[22];
                            auto& nv=img->module->GetContainer();
                            result=Kernel::ResultInvalidCombination;
                            if(p[23]==0&&p[25]==0&&
                                (fence==~u32{0}||
                                 nv.GetSyncpointManager().IsSyncpointAllocated(fence))){
                                if (fence != ~u32{0}) {
                                    const bool current_ready =
                                        WaitForPresentFence(
                                            fence, p[24], true);
#ifdef PS5_NATIVE
                                    {
                                        static std::atomic<u32> present_waits{};
                                        const auto n = present_waits.fetch_add(
                                            1, std::memory_order_relaxed) + 1;
                                        if (n <= 16 || (n & (n - 1)) == 0 ||
                                            (!current_ready && n <= 64))
                                            std::fprintf(stderr,
                                                "EDEN_NS2_PRESENT_WAIT count=%u fence=%u value=%u ready=%u\n",
                                                n, fence, p[24],
                                                static_cast<unsigned>(current_ready));
                                    }
#endif
                                    if (!current_ready &&
                                        c->previous_present_fence_id !=
                                            ~u32{0}) {
                                        static_cast<void>(
                                            WaitForPresentFence(
                                                c->previous_present_fence_id,
                                                c->previous_present_fence_value,
                                                true));
                                    }
                                }
                                if(!c->producer){
                                    // A stored producer means the complete VI2 setup succeeded.
                                    // Do not let an IPC retry skip Connect/OpenLayer after failure.
                                    std::shared_ptr<android::BufferQueueProducer> producer;
                                    auto container=m_vi->GetContainer();
                                    result=container->GetLayerProducerHandle(&producer,*c->layer);
                                    bool connected=false, opened=false;
                                    if(result.IsSuccess()){
                                        android::QueueBufferOutput output{};
                                        connected=producer && producer->Connect({},
                                            android::NativeWindowApi::Egl,false,&output)==
                                            android::Status::NoError;
                                        if(!connected || producer->SetBufferCount(16)!=
                                            android::Status::NoError)
                                            result=Kernel::ResultInvalidState;
                                    }
                                    if(result.IsSuccess()){
                                        s32 binder{};
                                        result=container->OpenLayer(&binder,*c->layer,m_aruid);
                                        opened=result.IsSuccess();
                                        if(opened)result=container->SetLayerVisibility(*c->layer,true);
                                    }
                                    if(result.IsSuccess()){
                                        c->producer=std::move(producer);
                                    }else{
                                        // No frame has been attached; undo only our own setup.
                                        if(opened)container->CloseLayer(*c->layer);
                                        if(connected)producer->Disconnect(android::NativeWindowApi::Egl);
                                    }
                                }else result=ResultSuccess;
#ifdef PS5_NATIVE
                                if (!result.IsSuccess()) {
                                    static std::atomic<u32> producer_reject{};
                                    const auto n = producer_reject.fetch_add(1, std::memory_order_relaxed) + 1;
                                    if (n <= 8 || (n & (n - 1)) == 0)
                                        std::fprintf(stderr,
                                            "EDEN_NS2_PRESENT_REJECT count=%u reason=producer slot=%u result=%08X producer=%u\n",
                                            n, slot, static_cast<unsigned>(result.raw),
                                            c->producer ? 1u : 0u);
                                }
#endif
                                // Release polling must be ready BEFORE
                                // QueueBuffer publishes its producer slot.
                                // If CreateEvent/Schedule throws afterwards,
                                // a frame is live with no retirement path and
                                // the TIPC caller never sees its accepted queue.
                                if(result.IsSuccess() && !m_poll){
                                    try {
                                        auto weak=std::weak_ptr<IVi2Session>(
                                            std::static_pointer_cast<IVi2Session>(
                                                shared_from_this()));
                                        auto timer=Core::Timing::CreateEvent(
                                            "NativeVi2Release",
                                            [weak](s64,std::chrono::nanoseconds)
                                                ->std::optional<std::chrono::nanoseconds>{
                                                if(auto self=weak.lock()){
                                                    // Present holds the service mutex while
                                                    // KHardwareTimer needs this clock thread.
                                                    // Skip a busy poll; the periodic event retries.
                                                    const std::unique_lock guard{
                                                        self->lock_service, std::try_to_lock};
                                                    if (guard.owns_lock())
                                                        self->Release(true);
                                                }
                                                return std::nullopt;
                                            });
                                        system.CoreTiming().ScheduleLoopingEvent(
                                            std::chrono::milliseconds{1},
                                            std::chrono::milliseconds{1},timer);
                                        m_poll=std::move(timer);
                                    } catch (const std::bad_alloc&) {
                                        result=Kernel::ResultOutOfResource;
                                    }
                                }
                                // Both host allocations must finish before the GraphicBuffer
                                // constructor acquires its NVMap duplicate/pin. An aliasing
                                // shared_ptr then needs no additional control block allocation.
                                std::shared_ptr<android::NvGraphicBuffer> native;
                                std::shared_ptr<std::optional<android::GraphicBuffer>> storage;
                                if(result.IsSuccess()){
                                    try {
                                        native=std::make_shared<android::NvGraphicBuffer>();
                                        storage=std::make_shared<std::optional<android::GraphicBuffer>>();
                                    } catch (const std::bad_alloc&) {
                                        result=Kernel::ResultOutOfResource;
                                    }
                                }
                                if(result.IsSuccess()){
                                    native->width=static_cast<s32>(width);
                                    native->height=static_cast<s32>(height);
                                    // Preference pitch is in 64-byte GOBs, while
                                    // NvGraphicBuffer::stride is in pixels: divide
                                    // by 8 Bpp for RGBA16F, 4 otherwise.
                                    native->stride=static_cast<s32>(
                                        pref[5]*(pref[6] == 5 ? 8U : 16U));
                                    native->format=pref[6] == 5
                                        ? android::PixelFormat::RgbaFp16
                                        : pref[6] == 4
                                            ? android::PixelFormat::Rgba1010102
                                            : android::PixelFormat::Rgba8888;
                                    native->external_format=native->format;
                                    native->buffer_id=img->buffer_id;native->offset=img->offset;
                                    auto& graphic=storage->emplace(nv.GetNvMapFile(),native);
                                    // GSV constructs its external GraphicBuffer directly,
                                    // bypassing SetPreallocatedBuffer. Reject a failed NVMap
                                    // duplicate/pin BEFORE AttachBuffer can publish an
                                    // unbacked guest image to the compositor.
                                    if (!graphic.HasValidNvMapBacking()) {
                                        result=Kernel::ResultInvalidState;
#ifdef PS5_NATIVE
                                        {
                                            static std::atomic<u32> nvmap_reject{};
                                            const auto n = nvmap_reject.fetch_add(1, std::memory_order_relaxed) + 1;
                                            if (n <= 8 || (n & (n - 1)) == 0)
                                                std::fprintf(stderr,
                                                    "EDEN_NS2_PRESENT_REJECT count=%u reason=nvmap slot=%u p5=%u pref5=%u pref6=%u %ux%u out=%ux%u buffer_id=%llu offset=%llu\n",
                                                    n, slot, p[5], pref[5], pref[6], width, height,
                                                    outw, outh,
                                                    static_cast<unsigned long long>(img->buffer_id),
                                                    static_cast<unsigned long long>(img->offset));
                                        }
#endif
                                    } else {
                                    std::shared_ptr<android::GraphicBuffer> buffer(std::move(storage), &graphic);
                                    s32 idx{};result=Kernel::ResultOutOfResource;
                                    const auto attached=c->producer->AttachBuffer(&idx,buffer,true);
                                    // AttachBuffer returns ReleaseAllBuffers as a success flag
                                    // after transferring the slot to the producer (Dequeued).
                                    // Treating it as failure strands that slot indefinitely.
                                    if(attached==android::Status::NoError ||
                                       attached==android::Status::ReleaseAllBuffers){
                                        android::QueueBufferInput input{};
                                        android::QueueBufferOutput output{};
                                        input.crop={0,0,static_cast<s32>(outw),
                                            static_cast<s32>(outh)};
                                        input.swap_interval=static_cast<s32>(GraphicsSupervisorProtocol::DecodePresentSwapInterval(p[12]));
                                        // QueueBuffer carries Android transform bits unchanged
                                        // (except InverseDisplay). Translate only the reviewed
                                        // native VI2 vertical-origin flag to FlipV.
                                        input.transform =
                                            (present_flags&PresentFlipVFlag)!=0
                                                ? static_cast<android::NativeWindowTransform>(
                                                      static_cast<u32>(
                                                          android::BufferTransformFlags::FlipV))
                                                : android::NativeWindowTransform::None;
                                        input.fence=android::Fence::NoFence();
                                        if(fence!=~u32{0}){
                                            input.fence.num_fences=1;
                                            input.fence.fences[0]={static_cast<s32>(fence),p[24]};
                                        }
                                        if(c->producer->QueueBuffer(idx,input,&output)==
                                            android::Status::NoError){
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
                                            std::fputs("EDEN_HOST_FRAME stage=vi2_queue_accepted\n", stderr);
#endif
                                            c->queued[slot]=idx;c->images[slot]=p[5];
                                            c->recorders[slot]=static_cast<u8>(p[18] & 0xf);
                                            c->queued_modules[slot]=img->module;
                                            c->retained[slot]=buffer;
                                            const u64 threshold=c->releases.Issue(slot);
                                            dependency={~*c->release_counter, 1U,
                                                        static_cast<u32>(threshold),
                                                        static_cast<u32>(threshold >> 32)};
                                            c->available&=~(u64{1}<<slot);result=ResultSuccess;
                                            // A failed AttachBuffer/QueueBuffer must not
                                            // become a predecessor dependency: no guest
                                            // frame was published. A successful fence-less
                                            // present also clears an older predecessor.
                                            c->previous_present_fence_id = fence;
                                            c->previous_present_fence_value =
                                                fence == ~u32{0} ? 0 : p[24];
#ifdef PS5_NATIVE
                                            {
                                                static std::atomic<u32> present_accept{};
                                                const auto n = present_accept.fetch_add(1, std::memory_order_relaxed) + 1;
                                                if (n <= 8 || (n & (n - 1)) == 0)
                                                    std::fprintf(stderr,
                                                        "EDEN_NS2_PRESENT_ACCEPT count=%u slot=%u idx=%d p5=%u %ux%u out=%ux%u pf=%u stride=%d pref5=%u fence=%u flags=%08X transform=%08X buffer_id=%llu offset=%llu\n",
                                                        n, slot, idx, p[5], width, height, outw, outh,
                                                        pref[6], native->stride, pref[5], fence,
                                                        present_flags,
                                                        static_cast<unsigned>(input.transform),
                                                        static_cast<unsigned long long>(img->buffer_id),
                                                        static_cast<unsigned long long>(img->offset));
                                            }
#endif
                                        }else{
#if defined(EDEN_HOST_FRAME_TRACE) && !defined(PS5_NATIVE)
                                            std::fputs("EDEN_HOST_FRAME stage=vi2_queue_rejected\n", stderr);
#endif
                                            // AttachBuffer already transferred a DEQUEUED slot.
                                            // QueueBuffer failed before handing it to the consumer:
                                            // CancelBuffer would leave its GraphicBuffer in a Free
                                            // slot and repeated failures exhaust all 16 VI2 slots.
                                            // Detach the exact slot while still DEQUEUED; never
                                            // detach an arbitrary released frame from the producer.
                                            if (c->producer->DetachBuffer(idx) !=
                                                android::Status::NoError) {
                                                c->producer->CancelBuffer(idx,input.fence);
                                            }
                                            result=Kernel::ResultInvalidState;
#ifdef PS5_NATIVE
                                            {
                                                static std::atomic<u32> queue_reject{};
                                                const auto n = queue_reject.fetch_add(1, std::memory_order_relaxed) + 1;
                                                if (n <= 8 || (n & (n - 1)) == 0)
                                                    std::fprintf(stderr,
                                                        "EDEN_NS2_PRESENT_REJECT count=%u reason=queue slot=%u idx=%d p5=%u pf=%u\n",
                                                        n, slot, idx, p[5], pref[6]);
                                            }
#endif
                                        }
                                    }else if(attached==android::Status::WouldBlock){
                                        // A busy native producer is transient, not a
                                        // failed NVMap allocation. No slot was attached.
                                        result=Kernel::ResultBusy;
#ifdef PS5_NATIVE
                                        {
                                            static std::atomic<u32> attach_busy_reject{};
                                            const auto n = attach_busy_reject.fetch_add(1, std::memory_order_relaxed) + 1;
                                            if (n <= 8 || (n & (n - 1)) == 0)
                                                std::fprintf(stderr,
                                                    "EDEN_NS2_PRESENT_REJECT count=%u reason=attach_busy slot=%u result=%08X\n",
                                                    n, slot, static_cast<unsigned>(result.raw));
                                        }
#endif
                                    }else{
                                        result=Kernel::ResultInvalidState;
#ifdef PS5_NATIVE
                                        {
                                            static std::atomic<u32> attach_reject{};
                                            const auto n = attach_reject.fetch_add(1, std::memory_order_relaxed) + 1;
                                            if (n <= 8 || (n & (n - 1)) == 0)
                                                std::fprintf(stderr,
                                                    "EDEN_NS2_PRESENT_REJECT count=%u reason=attach slot=%u status=%u\n",
                                                    n, slot, static_cast<unsigned>(attached));
                                        }
#endif
                                    }
                                    }
                                }
                            }
                        }
                    }
                }
                mask=c->available;
            }
        }
#ifdef PS5_NATIVE
        if (!result.IsSuccess()) {
            static std::atomic<u32> present_rejects{};
            const auto n = present_rejects.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 8 || (n & (n - 1)) == 0)
                std::fprintf(stderr,
                    "EDEN_NS2_PRESENT_REJECT count=%u result=%08X cmd=%08X,%08X p4=%08X p5=%08X p6=%08X p7=%08X p8=%08X\n",
                    n, static_cast<unsigned>(result.raw), p[0], p[1], p[4], p[5],
                    p[6], p[7], p[8]);
        }
#endif
        IPC::ResponseBuilder rb{ctx,8};rb.Push(result.raw);rb.Push(mask);
        for(const u32 word:dependency)rb.Push(word);
    }
    void Cancel(HLERequestContext& ctx) {
        const auto* p=ctx.CommandBuffer();Result result=Kernel::ResultInvalidCombination;
        u64 mask{};
        if(p[0]==0xf4&&p[1]==19){
            Client* c=Find(W(p,2));result=Kernel::ResultNotFound;
            if(c){
                const u32 slot=GraphicsSupervisorProtocol::DecodeBufferSlot(p[4]);
                result=Kernel::ResultInvalidState;
                if(slot<15&&!c->queued[slot]){c->available|=u64{1}<<slot;result=ResultSuccess;}
                mask=c->available;
            }
        }
        IPC::ResponseBuilder rb{ctx,8};rb.Push(result.raw);rb.Push(mask);
        for(u32 i=0;i<4;++i)rb.Push<u32>(0);
    }
    std::shared_ptr<IGraphicsSupervisor> m_owner;
    u64 m_aruid{};
    std::array<Client,16> m_clients{};
    u32 m_slots{};
    std::shared_ptr<VI::IApplicationDisplayService> m_vi;
    std::optional<u64> m_display;
    std::optional<u32> m_display_notification;
    std::array<std::optional<u64>,4> m_endpoints{};
    u32 m_refs{};
    std::array<u32,3> m_player_refs{};
    std::array<u32,3> m_player_notes{};
    std::array<u32,32> m_notes{};
    KernelHelpers::ServiceContext m_context;
    Kernel::KEvent* m_event{};
    bool m_move_event_reply{};
    Kernel::KEvent* m_present_wait_event{};
    Tegra::Host1x::SyncpointManager::ActionHandle m_present_wait_handle{};
    u32 m_present_wait_syncpoint{Tegra::Host1x::SyncpointManager::NUM_MAX_SYNCPOINTS};
    struct VsyncState {
        std::mutex mutex;
        std::vector<Kernel::KEvent*> events;
    };
    std::shared_ptr<VsyncState> m_vsync = std::make_shared<VsyncState>();
    std::vector<Kernel::KEvent*> m_vsync_events;
    std::array<Kernel::KEvent*, GraphicsSupervisorProtocol::RequestGroupCount>
        m_native_events{};
    std::array<std::optional<u64>, 15> m_recorded_ticks{};
    std::shared_ptr<Core::Timing::EventType> m_vsync_timer;
    std::shared_ptr<Core::Timing::EventType> m_poll;
};


class INativeChatGsvSession final : public ServiceFramework<INativeChatGsvSession> {
public:
    explicit INativeChatGsvSession(Core::System& system_)
        : ServiceFramework{system_, "nx2:chat:gsv"},
          m_context{system_, "nx2:chat:gsv"} {
        static const FunctionInfo functions[] = {
            {1, &INativeChatGsvSession::GetEventId, "GetEventId"},
            {11, &INativeChatGsvSession::GetEvent, "GetEvent"},
            {103, &INativeChatGsvSession::OpenVirtualDisplay, "OpenVirtualDisplay"},
        };
        RegisterHandlersTipc(functions);
    }

    ~INativeChatGsvSession() override {
        for (auto& [_, event] : m_events) {
            if (event) m_context.CloseEvent(event);
        }
    }

private:
    void GetEventId(HLERequestContext& ctx) {
        // SDK aborts when this exceeds 0x3ff. One idle event is sufficient
        // while Encore has no active GameChat room.
        NativeTipcReplyWords(ctx, {0});
    }

    void GetEvent(HLERequestContext& ctx) {
        const u32 id = ctx.CommandBuffer()[2];
        if (id > 0x3ff) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidArgument.raw);
            return;
        }
        auto*& event = m_events[id];
        if (!event) {
            char name[48]{};
            std::snprintf(name, sizeof(name), "nx2:chat:gsv:Event%u", id);
            try {
                event = m_context.CreateEvent(name);
            } catch (const std::bad_alloc&) {
                IPC::ResponseBuilder rb{ctx, 2};
                rb.Push(Kernel::ResultOutOfResource.raw);
                return;
            }
        }
        IPC::ResponseBuilder rb{ctx, 2, 1, 0};
        rb.Push(ResultSuccess.raw);
        rb.PushCopyObjects(ctx, event->GetReadableEvent());
    }

    void OpenVirtualDisplay(HLERequestContext& ctx) {
        NativeTipcReplyWords(ctx, {});
    }

    KernelHelpers::ServiceContext m_context;
    std::map<u32, Kernel::KEvent*> m_events;
};

class INativeCameraSession final : public ServiceFramework<INativeCameraSession> {
public:
    explicit INativeCameraSession(Core::System& system_)
        : ServiceFramework{system_, "nx2:camera"},
          m_context{system_, "nx2:camera"},
          m_event{m_context.CreateEvent("nx2:camera:Event")} {
        static const FunctionInfo functions[] = {
            {3, &INativeCameraSession::OpenCamera, "OpenCamera"},
            {4, &INativeCameraSession::FinalizeCamera, "FinalizeCamera"},
            {21, &INativeCameraSession::GetCameraEvent, "GetCameraEvent"},
            {29, &INativeCameraSession::QueryDeviceConnection, "QueryDeviceConnection"},
        };
        RegisterHandlers(functions);
    }

    ~INativeCameraSession() override {
        if (m_event) m_context.CloseEvent(m_event);
    }

private:
    void OpenCamera(HLERequestContext& ctx) {
        IPC::ResponseBuilder rb{ctx, 4};
        rb.Push(ResultSuccess);
        rb.Push<u64>(0);
    }

    // A console without a plugged-in camera still supports camera context
    // creation/finalization. The child owns no physical capture resources.
    void FinalizeCamera(HLERequestContext& ctx) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess.raw);
    }

    void GetCameraEvent(HLERequestContext& ctx) {
        IPC::ResponseBuilder rb{ctx, 2, 1};
        rb.Push(ResultSuccess);
        rb.PushCopyObjects(ctx, m_event->GetReadableEvent());
    }

    void QueryDeviceConnection(HLERequestContext& ctx) {
        // SDK 21 camera::QueryDeviceConnection treats 0x7c4 as no device,
        // while success advertises a camera that this backend cannot supply.
        // Keep OpenCamera successful (supported camera port) and the event
        // unsignaled (nothing attached); do not fabricate a video frame.
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push<u32>(0x7c4u);
    }

    KernelHelpers::ServiceContext m_context;
    Kernel::KEvent* m_event{};
};

IGraphicsSupervisor::IGraphicsSupervisor(Core::System& system_, Kernel::KProcess* process,
                                         u64 aruid)
    : ServiceFramework{system_, "IGraphicsSupervisor"}, m_process{process},
      m_bootstrap{aruid}, m_aruid{aruid},
      m_syncpt{std::make_shared<NativeSyncptState>(system_, process)} {
    m_process->Open(kernel);
    static const FunctionInfo functions[] = {
        {1, &IGraphicsSupervisor::Initialize, "InitializeWithTransferMemory"},
        {4, &IGraphicsSupervisor::Initialize, "Initialize"},
        {11, &IGraphicsSupervisor::BindProcess, "BindProcess"},
        {101, &IGraphicsSupervisor::CompleteBootstrap, "CompleteBootstrap"},
        {201, &IGraphicsSupervisor::CreateSyncptContext, "CreateSyncptContext"},
        {202, &IGraphicsSupervisor::OpenSyncptSession, "OpenSyncptSession"},
        {204, &IGraphicsSupervisor::AttachSyncptMemory, "AttachSyncptMemory"},
        {401, &IGraphicsSupervisor::InitializeGpuContext, "InitializeGpuContext"},
        {402, &IGraphicsSupervisor::InitializeGpuContext, "ActivateGpuContext"},
        {403, &IGraphicsSupervisor::DestroyGpuContext, "DestroyGpuContext"},
        {434, &IGraphicsSupervisor::RegisterGpuAddressSpace, "RegisterGpuAddressSpace"},
        {496, &IGraphicsSupervisor::OpenGpuSession, "OpenGpuSessionWithTransferMemory"},
        {497, &IGraphicsSupervisor::OpenGpuSession, "OpenGpuSession"},
        {498, &IGraphicsSupervisor::QueryDonatedTransferMemoryUsage, "TryQueryDonatedTransferMemoryUsage"},
        {1401, &IGraphicsSupervisor::OpenNvsrvSession, "OpenNvsrvSessionWithTransferMemory"},
        {1402, &IGraphicsSupervisor::OpenNvsrvSession, "OpenNvsrvSession"},
        {1411, &IGraphicsSupervisor::QueryNvDrvTransferMemoryUsage, "GetNvDrv2UserTransferMemoryUsage"},
        // GSV boot 1501/1502, plus optional 1503, are permission probes
        // (Lichii nx2 and EglantinePS5), NOT stateful image allocations.
        // Admit only an authenticated ready root; image ownership remains
        // enforced by the real downstream GPU/VI2 handlers.
        {1501, &IGraphicsSupervisor::CheckInterModuleImagePermission, "CreateInterModuleImageContext"},
        {1502, &IGraphicsSupervisor::CheckInterModuleImagePermission, "InitializeInterModuleImageContext"},
        {301, &IGraphicsSupervisor::InitializeDisplayContext, "InitializeDisplayContext"},
        {303, &IGraphicsSupervisor::FinalizeDisplayContext, "FinalizeDisplayContext"},
        {305, &IGraphicsSupervisor::OpenDisplaySession, "OpenDisplaySession"},
        {111, &IGraphicsSupervisor::CreateNativeMemory, "CreateNativeMemory"},
        {112, &IGraphicsSupervisor::DestroyNativeMemory, "DestroyNativeMemory"},
        {113, &IGraphicsSupervisor::BindNativeTransferMemory, "CreateNativeMemoryWithTransferMemory"},
        {114, &IGraphicsSupervisor::BindNativeMemory, "BindNativeMemory"},
        {115, &IGraphicsSupervisor::BootNativeMemoryManagement, "BootNativeMemoryManagement"},
        {423, &IGraphicsSupervisor::BindNativeGpuMemory, "BindNativeGpuMemory"},
        {429, &IGraphicsSupervisor::CreateNativeImage, "CreateNativeImage"},
        {430, &IGraphicsSupervisor::DestroyNativeImage, "DestroyNativeImage"},
        {314, &IGraphicsSupervisor::ConfigureNativeWindowImagePool, "DestroyNativeWindowAliasImagePool"},
        {315, &IGraphicsSupervisor::ConfigureNativeWindowImagePool, "CreateNativeWindowAliasImagePool"},
        // SwitchBrew 391 is the 16-word image preference + count size/alignment query.
        // Reuse the validated native layout calculator; unsupported formats fail closed.
        {391, &IGraphicsSupervisor::CalculateFeatureImagePoolRequirements, "CalculateRequiredBufferMemory"},
        {901, &IGraphicsSupervisor::InitializeVideoCodecContext, "InitializeVideoDecoderContext"},
        {1001, &IGraphicsSupervisor::UnavailableVideoEncoder, "CreateVideoEncoderContext"},
        {902, &IGraphicsSupervisor::OpenVideoDecoderSession, "OpenVideoDecoderSession"},
        {905, &IGraphicsSupervisor::OpenVideoDecoderSession, "OpenVideoDecoderSessionWithFlag"},
        {906, &IGraphicsSupervisor::OpenVideoDecoderSession, "OpenVideoDecoderSessionWithVersion"},
        {1002, &IGraphicsSupervisor::UnavailableVideoEncoder, "InitializeVideoEncoderContext"},
        {601, &IGraphicsSupervisor::InitializeFeatureContext, "InitializeCameraContext"},
        {602, &IGraphicsSupervisor::OpenCameraSession, "OpenCameraContext"},
        {1201, &IGraphicsSupervisor::InitializeFeatureContext, "InitializeChatContext"},
        {1202, &IGraphicsSupervisor::OpenChatSession, "OpenChatSession"},
        {991, &IGraphicsSupervisor::CalculateDecoderImagePoolBuffer, "CalculateDecoderImagePoolBuffer"},
        {911, &IGraphicsSupervisor::CreateVideoImagePool, "CreateVideoImagePool"},
        {1211, &IGraphicsSupervisor::CreateVideoImagePool, "CreateChatImagePool"},
        {912, &IGraphicsSupervisor::DestroyVideoImagePool, "DestroyVideoImagePool"},
        {1212, &IGraphicsSupervisor::DestroyVideoImagePool, "DestroyChatImagePool"},
        {961, &IGraphicsSupervisor::GetCpuVideoImageDescriptor, "GetCpuUserImageDescriptor"},
        {426, &IGraphicsSupervisor::MapVideoGpuImage, "MapNativeGpuImage"},
        {427, &IGraphicsSupervisor::UnmapVideoGpuImage, "UnmapNativeGpuImage"},
        {428, &IGraphicsSupervisor::QueryVideoGpuImage, "QueryNativeGpuImage"},
        {435, &IGraphicsSupervisor::CalculateNativeImageSize, "CalculateNativeImageSize"},
        {1291, &IGraphicsSupervisor::CalculateFeatureImagePoolRequirements, "CalculateChatImagePoolSize"},
        {1101, &IGraphicsSupervisor::ConfigureGraphicsFrameContext, "CreateGraphicsFrameContext"},
        {1102, &IGraphicsSupervisor::ConfigureGraphicsFrameContext, "InitializeGraphicsFrameContext"},
        {1111, &IGraphicsSupervisor::SetGraphicsFrameMode, "SetGraphicsFrameLengthMode"},
        {1112, &IGraphicsSupervisor::SetGraphicsFrameMode, "SetGraphicsFrameRestartMode"},
        {1113, &IGraphicsSupervisor::SetGraphicsFrameMode, "SetGraphicsFrameGpuTimesliceMode"},
        {1510, &IGraphicsSupervisor::CalculateNativeImageRequirements, "CalculateRequirements"},
        // Same feature-image sizing server template as 391/691/1291.
        {1691, &IGraphicsSupervisor::CalculateFeatureImagePoolRequirements, "CalculateFeatureImagePoolSize"},
        // Known optional SwitchBrew commands without a supported Encore backend.
        // Each ID has an explicit fail-closed TIPC handler; never fake Success.
        {187, &IGraphicsSupervisor::UnavailableDocumentedFeature, "QueryNativeMemoryNvsNvRmMemIdForDebug"},
        {211, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CreateDebugSyncDevice"},
        {212, &IGraphicsSupervisor::UnavailableDocumentedFeature, "DestroyDebugSyncDevice"},
        {213, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CreateDebugSyncCounter"},
        {214, &IGraphicsSupervisor::UnavailableDocumentedFeature, "DestroyDebugSyncCounter"},
        {215, &IGraphicsSupervisor::UnavailableDocumentedFeature, "ReportDebugSyncCounterValue"},
        {493, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CreateUserlandDebuggerSession"},
        {603, &IGraphicsSupervisor::DestroyCameraContext, "DestroyCameraContext"},
        {612, &IGraphicsSupervisor::UnavailableDocumentedFeature, "DestroyOutputBufferPool"},
        {613, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CreateAliasOutputBufferPool"},
        {614, &IGraphicsSupervisor::UnavailableDocumentedFeature, "DestroyAliasOutputBufferPool"},
        {615, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CreateOutputBufferPool"},
        {616, &IGraphicsSupervisor::UnavailableDocumentedFeature, "ReadFrameDataAsync"},
        {620, &IGraphicsSupervisor::UnavailableDocumentedFeature, "InitializeB"},
        {621, &IGraphicsSupervisor::UnavailableDocumentedFeature, "FinalizeB"},
        {622, &IGraphicsSupervisor::UnavailableDocumentedFeature, "ListCameras"},
        {623, &IGraphicsSupervisor::UnavailableDocumentedFeature, "OpenCamera"},
        {624, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CloseCamera"},
        {626, &IGraphicsSupervisor::UnavailableDocumentedFeature, "ListSensorMode"},
        {627, &IGraphicsSupervisor::UnavailableDocumentedFeature, "SetSensorMode"},
        {628, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetAvailableStreams"},
        {629, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetRequiredWorkBufferSize"},
        {630, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CreateStream"},
        {632, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetReadDoneEvent"},
        {633, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetStreamOutputSize"},
        {634, &IGraphicsSupervisor::UnavailableDocumentedFeature, "DestroyStream"},
        {636, &IGraphicsSupervisor::UnavailableDocumentedFeature, "ReadFrameDataAsync"},
        {637, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetAttachedEvent"},
        {638, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetDetachedEvent"},
        {639, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetFrameInfo"},
        {640, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetFrameInfo2"},
        {641, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetConnectionChangedEvent"},
        {650, &IGraphicsSupervisor::UnavailableDocumentedFeature, "SetPictureQualityConfig"},
        {651, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetPictureQualityConfig"},
        {652, &IGraphicsSupervisor::UnavailableDocumentedFeature, "SetDigitalWindow"},
        {653, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetDigitalWindow"},
        {654, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetDigitalWindowCapability"},
        {655, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetSupportedFunctions"},
        {656, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetSupportedDebugFunctions"},
        {657, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetCameraPrivacyCoverStatus"},
        {658, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetCameraDeviceTemperature"},
        {659, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetDeviceUniqueId"},
        {660, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetSensorMode"},
        {661, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetStride"},
        {662, &IGraphicsSupervisor::UnavailableDocumentedFeature, "UnlinkSensor"},
        {663, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetDeviceModel"},
        {664, &IGraphicsSupervisor::UnavailableDocumentedFeature, "SetRawSensorMode"},
        {665, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetAccessAllowed"},
        {666, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetHostDrivenAeRegion"},
        {667, &IGraphicsSupervisor::UnavailableDocumentedFeature, "SetHostDrivenAeRegion"},
        // Camera 691 shares the image-pool requirements query layout; Encore supports only
        // proven chat-camera image formats, and rejects unknown layouts.
        {691, &IGraphicsSupervisor::CalculateFeatureImagePoolRequirements, "CalculateImageArraySize"},
        {903, &IGraphicsSupervisor::ReleaseVideoDecoderAccess, "ReleaseVideoDecoderAccess"},
        {904, &IGraphicsSupervisor::UnavailableDocumentedFeature, "InitializeVideoDecoderContextForSystem"},
        {921, &IGraphicsSupervisor::UnavailableDocumentedFeature, "InitializeDecoderAliasImagePool"},
        {922, &IGraphicsSupervisor::UnavailableDocumentedFeature, "FinalizeDecoderAliasImagePool"},
        {1003, &IGraphicsSupervisor::UnavailableDocumentedFeature, "DestroyVideoEncoderContext"},
        {1004, &IGraphicsSupervisor::UnavailableDocumentedFeature, "InitializeVideoEncoderContextForSystem"},
        {1011, &IGraphicsSupervisor::UnavailableDocumentedFeature, "InitializeEncoderImagePool"},
        {1012, &IGraphicsSupervisor::UnavailableDocumentedFeature, "FinalizeEncoderImagePool"},
        {1021, &IGraphicsSupervisor::UnavailableDocumentedFeature, "InitializeEncoderAliasImagePool"},
        {1022, &IGraphicsSupervisor::UnavailableDocumentedFeature, "FinalizeEncoderAliasImagePool"},
        {1203, &IGraphicsSupervisor::UnavailableDocumentedFeature, "DestroyChatContext"},
        {1301, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CreateAdrawContext"},
        {1302, &IGraphicsSupervisor::UnavailableDocumentedFeature, "InitializeAdrawContext"},
        {1325, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetAdrawFrameBufferHandle"},
        {1326, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetAdrawImageHandle"},
        // Known Lichii NX2 GSV command IDs not yet backed by a guest-safe
        // implementation. Register their ABI names explicitly, fail closed
        // and never fabricate a native object, memory allocation or success.
        {5, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown5"},
        {120, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown120"},
        {121, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown121"},
        {122, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown122"},
        {123, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown123"},
        {124, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown124"},
        {125, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown125"},
        {126, &IGraphicsSupervisor::QuerySessionMode, "GetSessionFlag"},
        {131, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown131"},
        {133, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown133"},
        {311, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CreateFeatureImagePool311"},
        {312, &IGraphicsSupervisor::UnavailableDocumentedFeature, "DestroyFeatureImagePool312"},
        {321, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CreateFeatureImagePool321"},
        {361, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetFeatureCpuImageDescriptor361"},
        {424, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown424"},
        {425, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown425"},
        {436, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown436"},
        {461, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown461"},
        {462, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown462"},
        {463, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown463"},
        {464, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown464"},
        {465, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown465"},
        {466, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown466"},
        {467, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown467"},
        {468, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown468"},
        // Validated upstream GPU-group permission probe; real resources
        // still pass 401/402/497 and NVDRV admission independently.
        {494, &IGraphicsSupervisor::CheckGpuPermission494, "CheckPermission494"},
        {801, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CheckPermission801"},
        {802, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown802"},
        {803, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown803"},
        {811, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CreateFeatureImagePool811"},
        {812, &IGraphicsSupervisor::UnavailableDocumentedFeature, "DestroyFeatureImagePool812"},
        {813, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown813"},
        {814, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown814"},
        {861, &IGraphicsSupervisor::UnavailableDocumentedFeature, "GetFeatureCpuImageDescriptor861"},
        {891, &IGraphicsSupervisor::CalculateFeatureImagePoolRequirements, "CalculateFeatureImagePoolSize891"},
        {1091, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown1091"},
        {1121, &IGraphicsSupervisor::OpenGpuTimeSession, "OpenGpuTimeSession"},
        {1503, &IGraphicsSupervisor::CheckInterModuleImagePermission, "CheckPermission1503"},
        {1601, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CheckPermission1601"},
        {1602, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown1602"},
        {1603, &IGraphicsSupervisor::UnavailableDocumentedFeature, "Unknown1603"},
        {1611, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CreateFeatureImagePool1611"},
        {1612, &IGraphicsSupervisor::UnavailableDocumentedFeature, "DestroyFeatureImagePool1612"},
    };
    RegisterHandlersTipc(functions);
}
IGraphicsSupervisor::~IGraphicsSupervisor() {
    if (m_syncpt) m_syncpt->Shutdown();
    m_syncpt.reset();
    // Video GMMU mappings and their NVMap pins can outlive the last
    // supervisor reference. Retire prior GPU readers BEFORE the native
    // memory mutex and before any of those pins are dropped. During system
    // shutdown the GPU worker has already been stopped.
    if (m_native_module && system.IsPoweredOn() && !system.IsShuttingDown())
        system.GPU().WaitForIdle();
    // Release the real NVMap backing and page-table locks before the native
    // NVDRV session and the application KProcess lose their final owner.
    const std::scoped_lock lock{m_native_memory_mutex};
    if (m_native_module) {
        auto& nvmap = m_native_module->GetContainer().GetNvMapFile();
        // The GMMU VA owner outlives the mapping until it is retired.
        for (const auto& [key, mapping] : m_video_mappings) {
            if (mapping.address_space)
                mapping.address_space->UnmapNative4K(mapping.address, mapping.size);
        }
        m_video_mappings.clear();
        for (const auto& [first, pool] : m_video_pools.Records()) {
            nvmap.UnpinHandle(pool.backing);
            nvmap.FreeHandle(pool.backing, true);
        }
        // Retire internal image duplicates before their underlying NVMap
        // allocations; otherwise the backing remains busy at shutdown.
        for (const auto& [image_id, image] : m_native_images.Records())
            nvmap.FreeHandle(image.backing, true);
        // Use the same staged release as TIPC 112. Each successful child
        // drops its parent's pin, so retry blocked parents while progress
        // is possible, bounded by the number of owned IDs.
        const auto ids = m_native_memory.OwnedIds();
        for (;;) {
            const auto before = m_native_memory.Count();
            for (const u32 id : ids) {
                if (m_native_memory.Get(id))
                    (void)ReleaseNativeMemory(id);
            }
            if (m_native_memory.Count() == 0 || m_native_memory.Count() == before)
                break;
        }
        // Never force-close backing whose unlock is still outstanding.
        if (m_native_memory_session && !m_native_memory_session_close_failed &&
            m_native_memory.Count() == 0 && m_pending_native_releases.empty() &&
            m_native_parents.empty() && m_native_transfer_backings.empty()) {
            m_native_module->GetContainer().CloseSession(
                Nvidia::NvCore::SessionId{*m_native_memory_session});
        } else if (m_native_memory_session) {
            LOG_ERROR(Service_AM,
                      "NS2 GSV native session quarantined: unresolved NVMap owners");
        }
    }
    // If an externally referenced NVMap could not be retired above, keep its
    // TransferMemory ref deliberately open. Closing it here could unlock
    // physical pages while that external GPU owner still references them.
    for (const auto& [id, transfer] : m_native_transfer_backings) {
        (void)transfer;
        LOG_ERROR(Service_AM,
                  "NS2 native TransferMemory backing quarantined at shutdown: {}", id);
    }
    m_native_transfer_backings.clear();
    if (m_bootstrap_transfer_memory) {
        m_bootstrap_transfer_memory->Close(kernel);
        m_bootstrap_transfer_memory = nullptr;
        m_bootstrap_transfer_memory_size = 0;
    }
    m_process->Close(kernel);
}
Result IGraphicsSupervisor::HandleSyncRequest(Kernel::KServerSession& session,
                                               HLERequestContext& ctx) {
#ifdef PS5_NATIVE
    if (ctx.IsTipc()) {
        static std::atomic<unsigned> calls{0};
        const auto n = calls.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 48 || (n & (n - 1)) == 0)
            std::fprintf(stderr, "EDEN_NS2_IPC owner=graphics_supervisor cmd=%u known=%u count=%u\n",
                         static_cast<unsigned>(ctx.GetCommand()),
                         static_cast<unsigned>(handlers_tipc.contains(ctx.GetCommand())), n);
    }
#endif
    if (!ctx.IsTipc() || handlers_tipc.contains(ctx.GetCommand()))
        return ServiceFrameworkBase::HandleSyncRequest(session, ctx);
    const auto guard = LockService();
    InvokeRequestTipc(ctx);
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(Kernel::ResultNotImplemented.raw);
    return system.IsPoweredOn() ? ctx.WriteToOutgoingCommandBuffer() : ResultSuccess;
}
void IGraphicsSupervisor::Initialize(HLERequestContext& ctx) {
    const std::span<const u32> packet{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH};
    bool matches = false;
    Kernel::KTransferMemory* donated_transfer{};
    u64 donated_size{};
    Result result = Kernel::ResultInvalidCombination;
    if (ctx.GetCommand() == 1) {
        const auto request = GraphicsSupervisorProtocol::DecodeBootstrapTransferMemory(packet);
        if (request) {
            auto memory = ctx.GetObjectFromHandle<Kernel::KTransferMemory>(
                ctx.GetCopyHandle(0));
            matches = !memory.IsNull() && memory->GetOwner() == m_process &&
                      request->copied_handle == ctx.GetCopyHandle(0);
            // Never admit a work-buffer allocation exceeding its real
            // KTransferMemory backing; a malformed owner is not recoverable
            // by pretending to have allocated GPU pages.
            if (matches && request->size > memory->GetSize()) {
                IPC::ResponseBuilder rb{ctx, 2};
                rb.Push(Kernel::ResultInvalidSize.raw);
                return;
            }
            if (matches) {
                donated_transfer = memory.GetPointerUnsafe();
                donated_size = request->size;
            }
        }
        result = TranslateBootstrap(m_bootstrap.InitializeTransferMemory(packet, matches));
        if (result.IsSuccess() && donated_transfer) {
            // GSV owns the donated work buffer for the session lifetime.
            // Retain the kernel object even though Encore's HLE backend does
            // not suballocate storage from it.
            donated_transfer->Open(kernel);
            m_bootstrap_transfer_memory = donated_transfer;
            m_bootstrap_transfer_memory_size = donated_size;
        }
    } else {
        const auto request = GraphicsSupervisorProtocol::DecodeBootstrap(packet);
        if (request) {
            const auto process = ctx.GetObjectFromHandle<Kernel::KProcess>(
                request->process_handle);
            matches = !process.IsNull() && process.GetPointerUnsafe() == m_process;
        }
        result = TranslateBootstrap(m_bootstrap.Initialize(packet, matches));
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}
void IGraphicsSupervisor::BindProcess(HLERequestContext& ctx) {
    const std::span<const u32> packet{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH};
    bool matches = false;
    if (packet[0] == 0x1b && packet[1] == 0x80000000 && packet[2] == 2) {
        const auto process = ctx.GetObjectFromHandle<Kernel::KProcess>(ctx.GetCopyHandle(0));
        matches = !process.IsNull() && process.GetPointerUnsafe() == m_process;
    }
    const Result result = TranslateBootstrap(m_bootstrap.BindProcess(packet, matches));
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}
void IGraphicsSupervisor::CompleteBootstrap(HLERequestContext& ctx) {
    const std::span<const u32> packet{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH};
    const Result result = TranslateBootstrap(m_bootstrap.Complete(packet));
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}
void IGraphicsSupervisor::QuerySessionMode(HLERequestContext& ctx) {
    const std::span<const u32> packet{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH};
    u32 mode{};
    const Result result = TranslateBootstrap(m_bootstrap.QuerySessionMode(packet, mode));
    if (result.IsSuccess()) {
        NativeTipcReplyWords(ctx, {mode});
    } else {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
    }
}

void IGraphicsSupervisor::CheckInterModuleImagePermission(HLERequestContext& ctx) {
    const std::span<const u32> packet{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH};
    const Result result = TranslateBootstrap(
        m_bootstrap.CheckInterModuleImagePermission(packet, ctx.GetCommand()));
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}
void IGraphicsSupervisor::CheckGpuPermission494(HLERequestContext& ctx) {
    const std::span<const u32> packet{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH};
    const Result result = TranslateBootstrap(m_bootstrap.CheckGpuPermission494(packet));
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}
void IGraphicsSupervisor::InitializeGpuContext(HLERequestContext& ctx) {
    const std::span<const u32> packet{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH};
    const Result result = TranslateBootstrap(
        m_bootstrap.InitializeGpuContext(packet, ctx.GetCommand()));
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::DestroyGpuContext(HLERequestContext& ctx) {
    const std::span<const u32> packet{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH};
    // The kernel session and native GPU memory have independent owners.
    // The context may be retired only once those owners have released
    // their real GMMU mappings, NVMap pins and worker handles.
    const std::scoped_lock lock{m_native_memory_mutex};
    std::erase_if(m_gpu_sessions, [](const auto& weak) { return weak.expired(); });
    const bool resources_released =
        m_gpu_sessions.empty() && m_nvsrv_session.expired() &&
        m_native_memory.Count() == 0 && m_native_images.Count() == 0 &&
        m_video_pools.ImageCount() == 0 && m_video_mappings.empty() &&
        m_native_parents.empty() && m_native_transfer_backings.empty() &&
        m_pending_native_releases.empty() && !m_native_memory_session_close_failed &&
        (!m_native_memory_session || m_native_module);
    // The supervisor itself owns the last memory-session lease. Requiring
    // it to be absent before 403 makes a previously bound context impossible
    // to retire. Validate the packet and all other owners before dropping it.
    Result result = TranslateBootstrap(
        m_bootstrap.CanDestroyGpuContext(packet, resources_released));
    if (result.IsSuccess() && m_native_memory_session) {
        try {
            m_native_module->GetContainer().CloseSession(
                Nvidia::NvCore::SessionId{*m_native_memory_session});
            m_native_memory_session.reset();
        } catch (...) {
            // CloseSession may have decremented its refcount before failing.
            // Quarantine this lease, not a second potentially destructive close.
            m_native_memory_session_close_failed = true;
            result = Kernel::ResultInvalidState;
        }
    }
    if (result.IsSuccess()) {
        result = TranslateBootstrap(m_bootstrap.DestroyGpuContext(packet, true));
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::RegisterGpuAddressSpace(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    const std::array<u32, 3> command{packet[0], packet[1], packet[2]};
    const auto id = GpuSessionProtocol::DecodeRegisterAddressSpace(command);
    Result result = Kernel::ResultInvalidCombination;
    if (id) {
        result = Kernel::ResultInvalidState;
        if (m_bootstrap.GpuContextReady()) {
            result = Kernel::ResultNotFound;
            std::erase_if(m_gpu_sessions, [](const auto& weak) { return weak.expired(); });
            for (const auto& weak : m_gpu_sessions) {
                if (auto handler = weak.lock()) {
                    result = handler->RegisterAddressSpace(*id);
                    if (result.IsSuccess()) break;
                }
            }
        }
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

std::optional<IGraphicsSupervisor::PresentImage>
IGraphicsSupervisor::GetPresentImage(u32 id) {
    const std::scoped_lock lock{m_native_memory_mutex};
    const auto image=m_native_images.Get(id);
    if(!image||!image->window_pool||!m_native_module)return {};
    auto& container=m_native_module->GetContainer();
    const auto handle=container.GetNvMapFile().GetHandle(image->backing);
    if (!handle) return {};
    // FreeHandle/Alloc mutate allocation, retirement, address and session
    // under this exact handle mutex. Snapshot them before resolving an image
    // through its parent; no nested NVMap handle locks are held.
    Nvidia::NvCore::SessionId session_id{};
    VAddr child_address{};
    {
        const std::scoped_lock handle_lock{handle->mutex};
        if (!handle->allocated || handle->native_retired) return {};
        if (image->offset > handle->orig_size ||
            image->size > handle->orig_size - image->offset ||
            image->offset > std::numeric_limits<u32>::max()) return {};
        session_id = handle->session_id;
        child_address = handle->address;
    }
    const auto* session=container.GetSession(session_id);
    if(!session||session->process!=m_process)return {};
    u32 backing=image->backing,offset=static_cast<u32>(image->offset);
    if(const auto it=m_native_parents.find(backing);it!=m_native_parents.end()){
        const auto parent=container.GetNvMapFile().GetHandle(it->second);
        if (!parent) return {};
        VAddr parent_address{};
        Nvidia::NvCore::SessionId parent_session_id{};
        {
            const std::scoped_lock parent_lock{parent->mutex};
            if (!parent->allocated || parent->native_retired) return {};
            parent_address = parent->address;
            parent_session_id = parent->session_id;
        }
        const auto* parent_session=container.GetSession(parent_session_id);
        if (!parent_session || parent_session->process != m_process ||
            child_address < parent_address ||
            child_address - parent_address > std::numeric_limits<u32>::max()-offset)
            return {};
        offset+=static_cast<u32>(child_address-parent_address);
        backing=it->second;
    }
    const auto backing_handle=container.GetNvMapFile().GetHandle(backing);
    if (!backing_handle) return {};
    Nvidia::NvCore::SessionId backing_session_id{};
    {
        const std::scoped_lock backing_lock{backing_handle->mutex};
        if (!backing_handle->allocated || backing_handle->native_retired ||
            offset > backing_handle->orig_size ||
            image->size > backing_handle->orig_size - offset)
            return {};
        backing_session_id = backing_handle->session_id;
    }
    const auto* backing_session=container.GetSession(backing_session_id);
    if (!backing_session || backing_session->process != m_process)
        return {};
    // Allocate the handle token BEFORE acquiring a new NVMap duplicate.
    // Otherwise a bad_alloc here leaks the internal duplicate. The
    // shared_ptr(raw, deleter) constructor invokes the deleter if its
    // control-block allocation fails after the successful duplication.
    std::unique_ptr<u32> lease_token;
    try {
        lease_token = std::make_unique<u32>(backing);
    } catch (const std::bad_alloc&) {
        return {};
    }
    if (backing_handle->Duplicate(true) != Nvidia::NvResult::Success)
        return {};
    try {
        auto lease=std::shared_ptr<u32>(lease_token.release(),
            [module=m_native_module](u32* id){
                module->GetContainer().GetNvMapFile().FreeHandle(*id,true);
                delete id;
            });
        return PresentImage{image->preference,backing,offset,m_native_module,std::move(lease)};
    } catch (const std::bad_alloc&) {
        // shared_ptr invoked our NVMap deleter if its allocation failed.
        // Return an absent present image rather than unwinding through IPC.
        return {};
    }
}
void IGraphicsSupervisor::InitializeDisplayContext(HLERequestContext& ctx) {
    const auto* p=ctx.CommandBuffer();
    Result result=Kernel::ResultInvalidCombination;
    if(p[0]==0x13d&&p[1]==0)
        result=m_bootstrap.CurrentPhase()==GB::Phase::Ready
            ? ResultSuccess:Kernel::ResultInvalidState;
    if(result.IsSuccess())m_display_ready=true;
    IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
}
void IGraphicsSupervisor::FinalizeDisplayContext(HLERequestContext& ctx) {
    const auto* p=ctx.CommandBuffer();
    const Result result=p[0]==0x13f&&p[1]==0
        ? ResultSuccess:Kernel::ResultInvalidCombination;
    if(result.IsSuccess())m_display_ready=false;
    IPC::ResponseBuilder rb{ctx,2};rb.Push(result.raw);
}
void IGraphicsSupervisor::OpenDisplaySession(HLERequestContext& ctx) {
    const auto* p = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    Kernel::KClientSession* client{};
    if (p[0] == 0x141 && p[1] == 2 &&
        GraphicsSupervisorProtocol::IsSupportedDisplaySession(
            u64{p[2]} | (u64{p[3]} << 32))) {
        result = Kernel::ResultInvalidState;
        if (m_display_ready) {
            try {
                auto owner = std::static_pointer_cast<IGraphicsSupervisor>(shared_from_this());
                auto handler = std::make_shared<IVi2Session>(system, std::move(owner), m_aruid);
                result = CreateMetadataSession(system, ctx, std::move(handler), &client);
            } catch (const std::bad_alloc&) {
                result = Kernel::ResultOutOfResource;
            }
        }
    }
    // The Switch 2 SDK expects one MOVE handle descriptor for every native
    // GSV child session (305/202/497/1402 and video/feature children).
    // Internal AddMoveObject below is deliberate: the HLE serializer writes
    // its one handle into the same slot, then releases the KSession creator's
    // reference after handle_table.Add(). AddCopyObject would leak that ref.
    // On failure, never publish a descriptor or a null kernel object.
    // AddMoveObject may allocate after CreateMetadataSession published a
    // live KClientSession. On host OOM release its creator reference rather
    // than leaking a service session or throwing through the IPC handler.
    if (result.IsSuccess()) {
        try {
            ctx.AddMoveObject(client);
        } catch (const std::bad_alloc&) {
            client->Close(system.Kernel());
            result = Kernel::ResultOutOfResource;
        }
    }
    if (result.IsError()) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }
    IPC::ResponseBuilder rb{ctx, 2, 0, 1};
    rb.Push(result.raw);
}

// The GPU-time query itself is not available on PS5, but the SDK needs a
// valid child session at GSV 1121 before it can proceed with graphics setup.
void IGraphicsSupervisor::OpenGpuTimeSession(HLERequestContext& ctx) {
    const auto* p = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    Kernel::KClientSession* client{};
    if (p[0] == 16 + 1121 && p[1] == 0) {
        result = Kernel::ResultInvalidState;
        if (m_process != nullptr) {
            try {
                auto handler = std::make_shared<INativeGpuTimeSession>(system);
                result = CreateMetadataSession(system, ctx, std::move(handler), &client);
            } catch (const std::bad_alloc&) {
                result = Kernel::ResultOutOfResource;
            }
        }
    }
    if (result.IsSuccess()) {
        try {
            ctx.AddMoveObject(client);
        } catch (const std::bad_alloc&) {
            client->Close(system.Kernel());
            result = Kernel::ResultOutOfResource;
        }
    }
    if (result.IsError()) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }
    IPC::ResponseBuilder rb{ctx, 2, 0, 1};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::InitializeFeatureContext(HLERequestContext& ctx) {
    // SwitchBrew GSV 601/1201: no request parameters or return objects.
    // Do not acknowledge malformed IPC as a successful feature admission.
    const u32 command = ctx.GetCommand();
    const auto* packet = ctx.CommandBuffer();
    const bool valid = (command == 601 || command == 1201) &&
                       packet[0] == 16 + command && packet[1] == 0;
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(valid ? ResultSuccess.raw : Kernel::ResultInvalidCombination.raw);
}

void IGraphicsSupervisor::OpenCameraSession(HLERequestContext& ctx) {
    // Lichii/SDK observation: 602 carries u64 camera-context version 1 and
    // returns one MOVE CameraSession. Never serialize it as COPY or accept
    // a guessed zero-input shape.
    const auto* packet = ctx.CommandBuffer();
    const u64 version = u64{packet[2]} | (u64{packet[3]} << 32);
    if (packet[0] != 16 + 602 || packet[1] != 2 || version != 1) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidCombination.raw);
        return;
    }
    Kernel::KClientSession* client{};
    Result result = Kernel::ResultOutOfResource;
    try {
        auto handler = std::make_shared<INativeCameraSession>(system);
        result = CreateMetadataSession(system, ctx, std::move(handler), &client);
    } catch (const std::bad_alloc&) {
        result = Kernel::ResultOutOfResource;
    }
    if (result.IsSuccess()) {
        try {
            ctx.AddMoveObject(client);
        } catch (const std::bad_alloc&) {
            // Session publication failed: release its untransferred creator ref.
            client->Close(system.Kernel());
            result = Kernel::ResultOutOfResource;
        }
    }
    if (result.IsError()) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }
    // Publication happened only after AddMoveObject accepted the child.
    // Root 603 may now retire exactly this logical camera context; the
    // service framework owns the child kernel session and its lifetime.
    ++m_camera_contexts;
    IPC::ResponseBuilder rb{ctx, 2, 0, 1};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::DestroyCameraContext(HLERequestContext& ctx) {
    // An opened camera context is a real MOVE child session even when the
    // console has no camera connected. Finalize its root lease only after a
    // successful 602; unknown/malformed and double finalization fail closed.
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    if (packet[0] == 16 + 603 && packet[1] == 0) {
        result = Kernel::ResultInvalidState;
        if (m_camera_contexts != 0) {
            --m_camera_contexts;
            result = ResultSuccess;
        }
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::OpenChatSession(HLERequestContext& ctx) {
    // 1202: GameChat initialization needs one real MOVE session, not a COPY.
    const auto* packet = ctx.CommandBuffer();
    if (packet[0] != 16 + 1202 || packet[1] != 0) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidCombination.raw);
        return;
    }
    Kernel::KClientSession* client{};
    Result result = Kernel::ResultOutOfResource;
    try {
        auto handler = std::make_shared<INativeChatGsvSession>(system);
        result = CreateMetadataSession(system, ctx, std::move(handler), &client);
    } catch (const std::bad_alloc&) {
        result = Kernel::ResultOutOfResource;
    }
    if (result.IsSuccess()) {
        try {
            ctx.AddMoveObject(client);
        } catch (const std::bad_alloc&) {
            client->Close(system.Kernel());
            result = Kernel::ResultOutOfResource;
        }
    }
    if (result.IsError()) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }
    IPC::ResponseBuilder rb{ctx, 2, 0, 1};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::CreateSyncptContext(HLERequestContext& ctx) {
    // Horizon S2 GSV 201 has no input/output. The per-process SyncptState
    // was already constructed with this GSV session; 202 serves the child
    // session and 204 attaches the real transfer-memory mirrors.
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    if (packet[0] == 16 + 201 && packet[1] == 0) {
        result = m_syncpt && m_process &&
                         m_bootstrap.CurrentPhase() == GB::Phase::Ready
                     ? ResultSuccess : Kernel::ResultInvalidState;
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::OpenSyncptSession(HLERequestContext& ctx) {
    // SwitchBrew GSV 202 has no input and returns one MOVE SyncptSession.
    // Reject malformed TIPC before allocating a session or publishing a handle.
    const auto* packet = ctx.CommandBuffer();
    if (packet[0] != 16 + 202 || packet[1] != 0) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidCombination.raw);
        return;
    }
    // libounce _gsvSyncCreate keeps one shared session because a second
    // open while the first is alive is rejected by the native root.
    // Reopen only after the server has retired the previous child.
    if (!m_process || !m_syncpt || m_bootstrap.CurrentPhase() != GB::Phase::Ready ||
        !m_syncpt_session.expired()) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidState.raw);
        return;
    }
    Kernel::KClientSession* client{};
    std::shared_ptr<INativeSyncptSession> handler;
    Result result = Kernel::ResultOutOfResource;
    try {
        handler = std::make_shared<INativeSyncptSession>(system);
        result = CreateMetadataSession(system, ctx, handler, &client);
    } catch (const std::bad_alloc&) {
        result = Kernel::ResultOutOfResource;
    }
    if (result.IsSuccess()) {
        try {
            ctx.AddMoveObject(client);
            m_syncpt_session = handler;
        } catch (const std::bad_alloc&) {
            // The creator reference has not entered the outgoing queue.
            client->Close(system.Kernel());
            result = Kernel::ResultOutOfResource;
        }
    }
    if (result.IsSuccess()) {
        IPC::ResponseBuilder rb{ctx, 2, 0, 1};
        rb.Push(result.raw);
    } else {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
    }
}

void IGraphicsSupervisor::AttachSyncptMemory(HLERequestContext& ctx) {
    if (!m_syncpt || m_bootstrap.CurrentPhase() != GB::Phase::Ready) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidState.raw);
        return;
    }
    m_syncpt->Attach(ctx);
}

void IGraphicsSupervisor::OpenNvsrvSession(HLERequestContext& ctx) {
    // Switch 2 GSV 1402 returns a real NVDRV INvDrv2User session.
    // The guest uses this handle for NvRm channel setup before GPFIFO.
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    Kernel::KClientSession* client{};
    // The guest may close its COPY handle immediately after a successful
    // 1401. Keep the exact kernel memory alive through the child lifetime.
    std::shared_ptr<Kernel::KTransferMemory> donated;
    u64 donated_size{};
    bool valid_request = packet[0] == 16 + 1402 && packet[1] == 0;
    if (packet[0] == 16 + 1401) {
        if (const auto request = GraphicsSupervisorProtocol::DecodeNvDrvTransferSession(
                std::span<const u32>{packet, IPC::COMMAND_BUFFER_LENGTH})) {
            auto memory = ctx.GetObjectFromHandle<Kernel::KTransferMemory>(
                ctx.GetCopyHandle(0));
            result = Kernel::ResultInvalidHandle;
            if (!memory.IsNull() && memory->GetOwner() == m_process &&
                request->copied_handle == ctx.GetCopyHandle(0)) {
                result = Kernel::ResultInvalidSize;
                if (request->size <= memory->GetSize()) {
                    auto* owner = memory.GetPointerUnsafe();
                    owner->Open(kernel);
                    try {
                        // The shared_ptr constructor invokes the deleter
                        // even on control-block OOM. The kernel ref is owned.
                        donated = std::shared_ptr<Kernel::KTransferMemory>{
                            owner, [owner_kernel = &kernel](Kernel::KTransferMemory* transfer) {
                                transfer->Close(*owner_kernel);
                            }};
                        donated_size = request->size;
                        valid_request = true;
                    } catch (const std::bad_alloc&) {
                        result = Kernel::ResultOutOfResource;
                    }
                }
            }
        }
    }
    if (valid_request) {
        result = Kernel::ResultInvalidState;
        if (m_process && m_bootstrap.CurrentPhase() == GB::Phase::Ready) {
            // The firmware permits only one live 1402 user session and
            // specifies 0x200f3 when the guest tries to open another.
            // Do not take an extra NVDRV container reference on failure.
            if (!m_nvsrv_session.expired()) {
                result = Result{0x200f3};
            } else {
                try {
                    const auto service =
                        system.ServiceManager().GetService<Nvidia::NVDRV>("nvdrv:s", true);
                    const auto module = service ? service->GetModule() : nullptr;
                    if (module) {
                        // 1402/1401 may precede GPU 497 in the native SDK's
                        // initialization sequence. The NVDRV FDs must already
                        // be authenticated as Ampere at their FIRST ioctl,
                        // not wait for IGpuSession / GpuWorkerSharedState.
                        // Hold one process-generation ticket for this exact
                        // child KSession lifetime. Its custom deleter runs
                        // *after* NVDRV::~NVDRV has closed the NvCore session.
                        // Failed session publication and guest CloseHandle
                        // use the very same rollback path; the parent GSV
                        // only retains a weak handle, never a zombie owner.
                        auto pending = std::make_unique<Nvidia::NVDRV>(
                            system, module, "nx2:nvsrv");
                        auto& registry =
                            Nvidia::Devices::NativeGpuProcessRegistry::Instance();
                        if (!registry.Register(m_process)) {
                            result = Kernel::ResultOutOfResource;
                        } else {
                            // The shared_ptr raw-pointer constructor invokes
                            // this deleter even if its control-block
                            // allocation throws. No leaked process ticket.
                            std::shared_ptr<Nvidia::NVDRV> handler{
                                pending.release(),
                                [native_process = m_process, donated](Nvidia::NVDRV* child) mutable noexcept {
                                    delete child;
                                    Nvidia::Devices::NativeGpuProcessRegistry::Instance()
                                        .Unregister(native_process);
                                    // A weak child pointer can keep the control
                                    // block alive; release the donated memory
                                    // at child destruction, not at weak expiry.
                                    donated.reset();
                                }};
                            if (handler->InitializeForProcess(m_process)) {
                                result = CreateMetadataSession(system, ctx, handler, &client);
                                if (result.IsSuccess()) {
                                    m_nvsrv_session = handler;
                                    m_nvsrv_transfer_memory_size = donated_size;
                                }
                            }
                        }
                    }
                } catch (const std::bad_alloc&) {
                    result = Kernel::ResultOutOfResource;
                }
            }
        }
    }
    // Both native 1401 and 1402 return a MOVE descriptor; do not manufacture
    // a session until a process-owned TransferMemory passes 1401 validation.
    // TIPC 1402 returns a MOVE descriptor; fail-closed admission must never
    // publish a null handle. Preserve normal NVDRV/NS1 registration.
    // AddMoveObject may allocate after CreateMetadataSession published a
    // live KClientSession. On host OOM release its creator reference rather
    // than leaking a service session or throwing through the IPC handler.
    if (result.IsSuccess()) {
        try {
            ctx.AddMoveObject(client);
        } catch (const std::bad_alloc&) {
            client->Close(system.Kernel());
            result = Kernel::ResultOutOfResource;
        }
    }
    if (result.IsError()) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }
    IPC::ResponseBuilder rb{ctx, 2, 0, 1};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::QueryNvDrvTransferMemoryUsage(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    if (packet[0] != 16 + 1411 || packet[1] != 0) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidCombination.raw);
        return;
    }
    // This is the live 1401 donation, not the GSV 1/498 work buffer.
    // The HLE NVDRV session allocates its objects outside the donated
    // storage: no bytes have been suballocated, so used/peak remain zero.
    const auto child = m_nvsrv_session.lock();
    if (!child || !m_nvsrv_transfer_memory_size) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidState.raw);
        return;
    }
    NativeTipcReplyWords(ctx, {
        static_cast<u32>(m_nvsrv_transfer_memory_size),
        static_cast<u32>(m_nvsrv_transfer_memory_size >> 32),
        0, 0, 0, 0,
    });
}

void IGraphicsSupervisor::OpenGpuSession(HLERequestContext& ctx) {
    const std::span<const u32> packet{ctx.CommandBuffer(), IPC::COMMAND_BUFFER_LENGTH};
    // Only actual NVDRV service modules can back address-space FD creation.
    const auto source = system.ServiceManager().GetService<Nvidia::NVDRV>("nvdrv:s", true);
    const auto module = source ? source->GetModule() : nullptr;
    const auto gpu_session_version =
        GraphicsSupervisorProtocol::DecodeGpuSessionVersion(packet);
    Result result = gpu_session_version
        ? TranslateBootstrap(m_bootstrap.CanOpenGpuSession(packet, module != nullptr))
        : Kernel::ResultInvalidCombination;
    if (result.IsSuccess() && ctx.GetCommand() == 496) {
        // A TransferMemory work buffer is borrowed for the legacy GPU
        // session. HLE owns the real address spaces through NvCore, not the
        // unused work-buffer storage. Never accept another process's memory.
        const auto request = GraphicsSupervisorProtocol::DecodeGpuTransferSession(packet);
        if (!request) {
            result = Kernel::ResultInvalidCombination;
        } else {
            auto memory = ctx.GetObjectFromHandle<Kernel::KTransferMemory>(
                ctx.GetCopyHandle(0));
            result = Kernel::ResultInvalidHandle;
            if (!memory.IsNull() && memory->GetOwner() == m_process &&
                request->copied_handle == ctx.GetCopyHandle(0)) {
                result = request->size <= memory->GetSize()
                    ? ResultSuccess : Kernel::ResultInvalidSize;
            }
        }
    }
    Kernel::KClientSession* client{};
    if (result.IsSuccess()) {
        try {
            std::erase_if(m_gpu_sessions, [](const auto& weak) { return weak.expired(); });
            // Allocate the weak-owner slot BEFORE publishing a kernel session.
            // A later vector growth failure must not orphan that client handle.
            m_gpu_sessions.reserve(m_gpu_sessions.size() + 1);
            auto handler =
                std::make_shared<IGpuSession>(system, module, m_process, *gpu_session_version);
            result = CreateMetadataSession(system, ctx, handler, &client);
            if (result.IsSuccess()) {
                m_gpu_sessions.emplace_back(handler);
            }
        } catch (const std::bad_alloc&) {
            result = Kernel::ResultOutOfResource;
        }
    }
    // TIPC 497 must expose the guest's expected MOVE descriptor only on
    // successful bootstrap/NVDRV admission; no null session on failure.
    // AddMoveObject may allocate after CreateMetadataSession published a
    // live KClientSession. On host OOM release its creator reference rather
    // than leaking a service session or throwing through the IPC handler.
    if (result.IsSuccess()) {
        try {
            ctx.AddMoveObject(client);
        } catch (const std::bad_alloc&) {
            client->Close(system.Kernel());
            result = Kernel::ResultOutOfResource;
        }
    }
    if (result.IsError()) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }
    IPC::ResponseBuilder rb{ctx, 2, 0, 1};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::QueryDonatedTransferMemoryUsage(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    if (packet[0] != 16 + 498 || packet[1] != 0) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidCombination.raw);
        return;
    }
    // This query only exists for the TransferMemory boot form. Remote-memory
    // bootstrap did not donate a work buffer and must not receive a synthetic
    // success. Encore's HLE services retain the real buffer but intentionally
    // allocate their runtime objects elsewhere, so used and peak are exactly 0.
    if (!m_bootstrap_transfer_memory || m_bootstrap_transfer_memory_size == 0) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidState.raw);
        return;
    }
    NativeTipcReplyWords(ctx, {
        static_cast<u32>(m_bootstrap_transfer_memory_size),
        static_cast<u32>(m_bootstrap_transfer_memory_size >> 32),
        0, 0, 0, 0,
    });
}

static Result NativeMemoryError(GraphicsSupervisorProtocol::NativeMemoryStatus status) {
    using S = GraphicsSupervisorProtocol::NativeMemoryStatus;
    switch (status) {
    case S::Success:       return ResultSuccess;
    case S::InvalidSize:   return Kernel::ResultInvalidSize;
    case S::InvalidAddress:return Kernel::ResultInvalidAddress;
    case S::InvalidHandle: return Kernel::ResultInvalidHandle;
    case S::AlreadyBound:  return Kernel::ResultInvalidState;
    case S::OutOfResource: return Kernel::ResultOutOfResource;
    }
    return Kernel::ResultNotImplemented;
}
static u64 NativeU64(const u32* packet, size_t word) {
    return u64{packet[word]} | (u64{packet[word + 1]} << 32);
}
void IGraphicsSupervisor::BootNativeMemoryManagement(HLERequestContext& ctx) {
    // TIPC 115 exchanges an input u64 feature request for an output u64
    // negotiated mask. Older SDKs call it after 204 and before GPU 497.
    const auto* packet = ctx.CommandBuffer();
    if (packet[0] != 16 + 115 || packet[1] != 2) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidCombination.raw);
        return;
    }
    const auto service = system.ServiceManager().GetService<Nvidia::NVDRV>("nvdrv:s", true);
    const auto module = service ? service->GetModule() : nullptr;
    if (!m_process || m_bootstrap.CurrentPhase() != GB::Phase::Ready || !module) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidState.raw);
        return;
    }
    const u64 requested = u64{packet[2]} | (u64{packet[3]} << 32);
    const u64 granted = GraphicsSupervisorProtocol::GrantNativeMemoryFeatures(requested, true);
    NativeTipcReplyWords(ctx, {static_cast<u32>(granted), static_cast<u32>(granted >> 32)});
}

void IGraphicsSupervisor::ConfigureGraphicsFrameContext(HLERequestContext& ctx) {
    const u32 command_id = ctx.GetCommand();
    const std::array<u32, 2> command{ctx.CommandBuffer()[0], ctx.CommandBuffer()[1]};
    Result result = Kernel::ResultInvalidCombination;
    if (GraphicsSupervisorProtocol::IsGraphicsFrameContextCommand(command, command_id)) {
        const std::scoped_lock lock{m_graphics_frame_mutex};
        result = Kernel::ResultInvalidState;
        if (m_bootstrap.CurrentPhase() == GB::Phase::Ready) {
            // EglantinePS5 and Lichii handle 1101/1102 as independent
            // permission checks. Neither command creates a host object,
            // so ordering/repetition must not reject an authenticated SDK
            // client. 1102 additionally admits later bounded 1111-1113
            // scheduling-policy requests, without changing GPU/VI2 lifetime.
            if (command_id == 1102)
                m_graphics_frame_initialized = true;
            result = ResultSuccess;
        }
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::SetGraphicsFrameMode(HLERequestContext& ctx) {
    const u32 command_id = ctx.GetCommand();
    const std::array<u32, 3> command{
        ctx.CommandBuffer()[0], ctx.CommandBuffer()[1], ctx.CommandBuffer()[2]};
    Result result = Kernel::ResultInvalidCombination;
    if (const auto setting =
            GraphicsSupervisorProtocol::DecodeGraphicsFrameSetting(command, command_id)) {
        const std::scoped_lock lock{m_graphics_frame_mutex};
        result = Kernel::ResultInvalidState;
        if (m_graphics_frame_initialized) {
            switch (setting->command) {
            case 1111:
                m_graphics_frame_length = setting->value;
                break;
            case 1112:
                m_graphics_frame_restart_mode = setting->value;
                break;
            case 1113:
                m_graphics_frame_timeslice_mode = setting->value;
                break;
            default:
                IPC::ResponseBuilder rb{ctx, 2};
                rb.Push(Kernel::ResultInvalidCombination.raw);
                return;
            }
            // These are GSV scheduling policy records. VI2 owns actual
            // presentation cadence on this host; accepting the negotiated
            // values must not invent a GPU drain or alter unrelated queues.
            result = ResultSuccess;
        }
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::CreateNativeMemory(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    u32 id{};
    if (packet[0] == 0x7f && packet[1] == 3 && packet[2] <= 3) {
        result = Kernel::ResultInvalidState;
        if (m_bootstrap.GpuContextReady()) {
            const u64 size = NativeU64(packet, 3);
            result = NativeMemoryError(
                size == 0 || size > GraphicsSupervisorProtocol::NativeMemoryLedger::MaxGuestMemory ||
                (size & (Kernel::PageSize - 1))
                    ? GraphicsSupervisorProtocol::NativeMemoryStatus::InvalidSize
                    : GraphicsSupervisorProtocol::NativeMemoryStatus::Success);
            if (result.IsSuccess()) {
                const std::scoped_lock lock{m_native_memory_mutex};
                result = Kernel::ResultOutOfResource;
                if (m_native_memory_session_close_failed) {
                    result = Kernel::ResultInvalidState;
                } else if (m_native_memory.Count() <
                    GraphicsSupervisorProtocol::NativeMemoryLedger::MaxEntries) {
                    if (!m_native_module) {
                        const auto service =
                            system.ServiceManager().GetService<Nvidia::NVDRV>("nvdrv:s", true);
                        m_native_module = service ? service->GetModule() : nullptr;
                    }
                    if (m_native_module) {
                        auto& nvmap = m_native_module->GetContainer().GetNvMapFile();
                        std::shared_ptr<Nvidia::NvCore::NvMap::Handle> handle;
                        if (nvmap.CreateHandle(size, handle) == Nvidia::NvResult::Success) {
                            id = handle->id;
                            const auto status = m_native_memory.Adopt(id, size);
                            if (status == GraphicsSupervisorProtocol::NativeMemoryStatus::Success) {
                                result = ResultSuccess;
                            } else {
                                handle.reset();
                                nvmap.FreeHandle(id, false);
                                id = 0;
                                result = NativeMemoryError(status);
                            }
                        }
                    }
                }
            }
        }
    }
    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(result.raw);
    rb.Push(id);
}

Result IGraphicsSupervisor::ReleaseNativeMemory(u32 id) {
    const auto record = m_native_memory.Get(id);
    if (!record || !m_native_module) return Kernel::ResultNotFound;
    auto& nvmap = m_native_module->GetContainer().GetNvMapFile();
    auto pending = m_pending_native_releases.find(id);
    if (pending == m_pending_native_releases.end()) {
        auto handle = nvmap.GetHandle(id);
        if (!handle) return Kernel::ResultInvalidState;
        // Reserve recovery state before any destructive NVMap operation.
        try {
            const auto [it, inserted] = m_pending_native_releases.try_emplace(
                id, PendingNativeRelease{std::weak_ptr<void>{handle}, 0, 0, false});
            if (!inserted) return Kernel::ResultInvalidState;
            pending = it;
        } catch (const std::bad_alloc&) {
            return Kernel::ResultOutOfResource;
        }
        handle.reset(); // FreeHandle's weak lifetime determines can_unlock.
        std::optional<Nvidia::NvCore::NvMap::FreeInfo> freed;
        try {
            freed = nvmap.FreeHandleIfUnpinned(id);
        } catch (...) {
            // The destructive call may have partially changed SMMU state.
            // Retain the recovery record and never repeat that call.
            return Kernel::ResultInvalidState;
        }
        if (!freed) {
            m_pending_native_releases.erase(pending);
            return Kernel::ResultBusy;
        }
        pending->second.address = freed->address;
        pending->second.size = freed->size;
        pending->second.nvmap_freed = true;
    }
    // A surviving host owner or an incomplete free is not permission to
    // unlock guest pages. On retry never free the same NVMap handle again.
    if (!pending->second.nvmap_freed) return Kernel::ResultInvalidState;
    if (!pending->second.lifetime.expired()) return Kernel::ResultBusy;
    if (record->bound) {
        if (const auto transfer = m_native_transfer_backings.find(id);
            transfer != m_native_transfer_backings.end()) {
            transfer->second->Close(kernel);
            m_native_transfer_backings.erase(transfer);
        } else {
            const auto result = m_process->GetPageTable().UnlockForDeviceAddressSpace(
                pending->second.address, pending->second.size);
            if (result.IsError()) return result;
        }
    }
    // Only now is the backing retired. Keep the parent pin across every
    // failed unlock or pending external owner, including a retry of 112.
    if (const auto parent = m_native_parents.find(id);
        parent != m_native_parents.end()) {
        nvmap.UnpinHandle(parent->second);
        nvmap.FreeHandle(parent->second, true);
        m_native_parents.erase(parent);
    }
    m_pending_native_releases.erase(pending);
    return NativeMemoryError(m_native_memory.Destroy(id));
}

void IGraphicsSupervisor::DestroyNativeMemory(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    if (packet[0] == 0x80 && packet[1] == 1) {
        const std::scoped_lock lock{m_native_memory_mutex};
        result = ReleaseNativeMemory(packet[2]);
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::BindNativeTransferMemory(HLERequestContext& ctx) {
    const std::array<u32, 9> packet{
        ctx.CommandBuffer()[0], ctx.CommandBuffer()[1], ctx.CommandBuffer()[2],
        ctx.CommandBuffer()[3], ctx.CommandBuffer()[4], ctx.CommandBuffer()[5],
        ctx.CommandBuffer()[6], ctx.CommandBuffer()[7], ctx.CommandBuffer()[8]};
    const auto request = GraphicsSupervisorProtocol::DecodeNativeTransferMemoryBind(packet);
    Result result = Kernel::ResultInvalidCombination;
    if (!request) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }

    const u32 copy_handle = ctx.GetCopyHandle(0);
    auto transfer = ctx.GetObjectFromHandle<Kernel::KTransferMemory>(copy_handle);
    result = Kernel::ResultInvalidHandle;
    if (transfer.IsNull() || request->copied_handle != copy_handle ||
        transfer->GetOwner() != m_process) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }
    if (GetInteger(transfer->GetSourceAddress()) != request->address ||
        transfer->GetSize() != request->size) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidSize.raw);
        return;
    }

    const std::scoped_lock lock{m_native_memory_mutex};
    result = Kernel::ResultInvalidState;
    if (!m_bootstrap.GpuContextReady() || !m_native_module ||
        m_native_memory_session_close_failed ||
        m_pending_native_releases.contains(request->memory) ||
        m_native_transfer_backings.contains(request->memory)) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }
    const auto validated =
        m_native_memory.ValidateBind(request->memory, request->address, request->size);
    if (validated != GraphicsSupervisorProtocol::NativeMemoryStatus::Success) {
        result = NativeMemoryError(validated);
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }

    auto& container = m_native_module->GetContainer();
    auto& nvmap = container.GetNvMapFile();
    auto handle = nvmap.GetHandle(request->memory);
    if (!handle || handle->allocated) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidState.raw);
        return;
    }
    if (!m_native_memory_session) {
        try {
            m_native_memory_session = container.OpenSession(m_process).id;
        } catch (const std::bad_alloc&) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultOutOfResource.raw);
            return;
        }
    }

    // Reserve the persistent owner node before publishing any NVMap state.
    // Once Handle::Alloc succeeds, NativeMemoryLedger::Bind cannot allocate
    // and cannot fail because the same mutex protects the validated record.
    decltype(m_native_transfer_backings)::iterator retained;
    try {
        const auto [it, inserted] =
            m_native_transfer_backings.try_emplace(request->memory, nullptr);
        if (!inserted) {
            IPC::ResponseBuilder rb{ctx, 2};
            rb.Push(Kernel::ResultInvalidState.raw);
            return;
        }
        retained = it;
    } catch (const std::bad_alloc&) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultOutOfResource.raw);
        return;
    }

    transfer->Open(kernel);
    retained->second = transfer.GetPointerUnsafe();
    const auto allocated = handle->Alloc(
        {}, Kernel::PageSize, 0, request->address,
        Nvidia::NvCore::SessionId{*m_native_memory_session});
    if (allocated != Nvidia::NvResult::Success) {
        retained->second->Close(kernel);
        m_native_transfer_backings.erase(retained);
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(allocated == Nvidia::NvResult::InsufficientMemory
                    ? Kernel::ResultOutOfResource.raw
                    : Kernel::ResultInvalidState.raw);
        return;
    }

    const auto bound =
        m_native_memory.Bind(request->memory, request->address, request->size);
    if (bound != GraphicsSupervisorProtocol::NativeMemoryStatus::Success) {
        // Unreachable after ValidateBind under m_native_memory_mutex. Do not
        // drop the TransferMemory ref if that invariant is ever violated:
        // Handle::Alloc has already published an address consumed by SMMU.
        LOG_CRITICAL(Service_AM,
                     "NS2 TIPC 113 ledger changed after validated NVMap bind id={}",
                     request->memory);
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(Kernel::ResultInvalidState.raw);
        return;
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess.raw);
}

Result IGraphicsSupervisor::BindNativeMemoryBacking(
    u32 id, u64 address, u64 size, u64 flags, u64 offset) {
    if (!m_bootstrap.GpuContextReady() || m_native_memory_session_close_failed ||
        m_pending_native_releases.contains(id))
        return Kernel::ResultInvalidState;
    if ((flags != 0 && flags != 2) || offset != 0)
        return Kernel::ResultNotImplemented;
    const auto record = m_native_memory.Get(id);
    const auto validated = m_native_memory.ValidateBind(id, address, size);
    if (validated != GraphicsSupervisorProtocol::NativeMemoryStatus::Success)
        return NativeMemoryError(validated);
    if (!record || record->size != size || address == 0)
        return Kernel::ResultInvalidSize;
    if (!m_native_module) return Kernel::ResultInvalidState;

    auto& nvmap = m_native_module->GetContainer().GetNvMapFile();
    const auto handle = nvmap.GetHandle(id);
    if (!handle || handle->allocated) return Kernel::ResultInvalidState;
    auto& table = m_process->GetPageTable();
    if (!table.Contains(address, size)) return Kernel::ResultInvalidCurrentMemory;
    const u64 end = address + size; // Bounds checked by the owned ledger.
    for (u64 cursor = address; cursor < end;) {
        Kernel::KMemoryInfo info{};
        Kernel::Svc::PageInfo page{};
        const Result query = table.QueryInfo(&info, &page, cursor);
        if (query.IsError() || info.m_size == 0 ||
            info.m_address > cursor ||
            info.m_size > std::numeric_limits<u64>::max() - info.m_address ||
            (info.m_state & Kernel::KMemoryState::FlagMapped) !=
                Kernel::KMemoryState::FlagMapped ||
            (flags == 2 &&
             (info.m_state & Kernel::KMemoryState::FlagCanDeviceMap) !=
                 Kernel::KMemoryState::FlagCanDeviceMap))
            return Kernel::ResultInvalidCurrentMemory;
        const u64 next = info.m_address + info.m_size;
        if (next <= cursor) return Kernel::ResultInvalidCurrentMemory;
        cursor = next;
    }

    // A first NVDRV session can allocate host session/SMMU state. Acquire
    // that owner before locking any guest pages: if it fails there is
    // nothing to unlock, no bound child and no orphaned NVMap backing.
    if (!m_native_memory_session) {
        try {
            m_native_memory_session =
                m_native_module->GetContainer().OpenSession(m_process).id;
        } catch (const std::bad_alloc&) {
            return Kernel::ResultOutOfResource;
        }
    }
    bool is_io{};
    const Result locked = table.LockForMapDeviceAddressSpace(
        &is_io, address, size, Kernel::KMemoryPermission::None, true, true);
    if (locked.IsError()) return locked;
    if (is_io) {
        table.UnlockForDeviceAddressSpace(address, size);
        return Kernel::ResultNotImplemented;
    }
    const auto alloc = handle->Alloc(
        {}, Kernel::PageSize, 0, address,
        Nvidia::NvCore::SessionId{*m_native_memory_session});
    if (alloc != Nvidia::NvResult::Success) {
        table.UnlockForDeviceAddressSpace(address, size);
        return Kernel::ResultOutOfResource;
    }
    return NativeMemoryError(m_native_memory.Bind(id, address, size));
}

void IGraphicsSupervisor::BindNativeMemory(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    if (packet[0] == 0x82 && packet[1] == 9) {
        const u32 id = packet[2];
        const u64 address = NativeU64(packet, 3);
        const u64 size = NativeU64(packet, 5);
        const u64 flags = NativeU64(packet, 7);
        const u64 offset = NativeU64(packet, 9);
        const std::scoped_lock lock{m_native_memory_mutex};
        result = BindNativeMemoryBacking(id, address, size, flags, offset);
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::BindNativeGpuMemory(HLERequestContext& ctx) {
    const std::span<const u32> packet{ctx.CommandBuffer(), 14};
    Result result = Kernel::ResultInvalidCombination;
    if (const auto request =
            GraphicsSupervisorProtocol::DecodeNativeParentBind(packet)) {
        const std::scoped_lock lock{m_native_memory_mutex};
        result = Kernel::ResultNotFound;
        if (m_native_module && m_native_memory.Get(request->child) &&
            !m_pending_native_releases.contains(request->child) &&
            !m_pending_native_releases.contains(request->parent) &&
            !m_native_parents.contains(request->child)) {
            auto& container = m_native_module->GetContainer();
            auto& nvmap = container.GetNvMapFile();
            const auto parent = nvmap.GetHandle(request->parent);
            if (parent) {
                // A last guest NVMap free can retire the allocation while
                // this GSV service owns only a shared_ptr. Read its generation,
                // real guest extent and address under the SAME mutex as Free.
                // Do not retain the handle lock across Duplicate/Pin/AS maps.
                Nvidia::NvCore::SessionId parent_session_id{};
                bool parent_range_valid{};
                {
                    const std::scoped_lock parent_lock{parent->mutex};
                    const u64 offset = request->parent_offset;
                    parent_range_valid =
                        parent->allocated && !parent->native_retired &&
                        (parent->dupes > 0 || parent->internal_dupes > 0 ||
                         parent->pins > 0) &&
                        offset <= parent->orig_size &&
                        request->size <= parent->orig_size - offset &&
                        offset <= std::numeric_limits<u64>::max() - parent->address &&
                        parent->address + offset == request->address;
                    if (parent_range_valid)
                        parent_session_id = parent->session_id;
                }
                const auto* session = parent_range_valid
                    ? container.GetSession(parent_session_id) : nullptr;
                if (session && session->process == m_process) {
                    result = Kernel::ResultOutOfResource;
                    // Reserve the parent/child ledger node BEFORE Duplicate,
                    // PinHandle, guest page-lock and child NVMap Alloc. A
                    // post-bind std::map::emplace OOM previously left a
                    // bound child with no parent pin owner or rollback path.
                    auto staged_parent = m_native_parents.end();
                    try {
                        const auto [it, inserted] = m_native_parents.try_emplace(
                            request->child, request->parent);
                        if (inserted) staged_parent = it;
                    } catch (const std::bad_alloc&) {
                        // No guest or NVDRV state has been changed.
                    }
                    if (staged_parent != m_native_parents.end()) {
                        const bool duplicated =
                            parent->Duplicate(true) == Nvidia::NvResult::Success;
                        if (duplicated) {
                            const auto pinned = nvmap.PinHandle(request->parent, false);
                            if (pinned) {
                                result = BindNativeMemoryBacking(
                                    request->child, request->address,
                                    request->size, 2, 0);
                                if (result.IsError())
                                    nvmap.UnpinHandle(request->parent);
                            }
                        }
                        if (result.IsError()) {
                            if (duplicated)
                                nvmap.FreeHandle(request->parent, true);
                            m_native_parents.erase(staged_parent);
                        }
                    }
                }
            }
        }
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

std::shared_ptr<Nvidia::Devices::nvhost_as_gpu>
IGraphicsSupervisor::FindRegisteredGpuAddressSpace(u32 fd) {
    // The process identity is enforced by IGpuSession's registered FD owner.
    // A numeric FD alone must never grant access to another KProcess GMMU.
    for (const auto& weak : m_gpu_sessions) {
        if (const auto session = weak.lock()) {
            if (auto as = session->GetRegisteredAddressSpace(fd))
                return as;
        }
    }
    return {};
}

// Select only pool IDs whose memory is owned, CPU bound, and still backed by
// the process that created this graphics supervisor. No synthetic image ID.
std::optional<IGraphicsSupervisor::VideoSurface>
IGraphicsSupervisor::LookupVideoSurface(u32 image_id) {
    const std::scoped_lock lock{m_native_memory_mutex};
    const auto view = m_video_pools.Lookup(image_id);
    if (!view || !m_native_module || !m_process) return {};
    const auto record = m_native_memory.Get(view->backing);
    if (!record || !record->bound || !record->guest_address ||
        view->offset > record->size || view->size > record->size - view->offset ||
        record->guest_address > std::numeric_limits<u64>::max() - view->offset)
        return {};
    auto& container = m_native_module->GetContainer();
    const auto handle = container.GetNvMapFile().GetHandle(view->backing);
    if (!handle) return {};
    Nvidia::NvCore::SessionId session_id{};
    {
        // A pool keeps one internal NVMap duplicate and one physical pin
        // until its final 912/1212 teardown, serialized by this supervisor
        // mutex. FreeHandle and UnpinHandle use the handle's own mutex:
        // take a coherent owner/address snapshot before exposing the image.
        const std::scoped_lock handle_lock{handle->mutex};
        if (!handle->allocated || handle->native_retired ||
            handle->internal_dupes <= 0 || handle->pins <= 0 ||
            !handle->d_address || handle->size < record->size ||
            handle->address != record->guest_address)
            return {};
        session_id = handle->session_id;
    }
    const auto* session = container.GetSession(session_id);
    if (!session || session->process != m_process) return {};
    const u64 address = record->guest_address + view->offset;
    if (!m_process->GetMemory().IsValidVirtualAddressRange(
            Common::ProcessAddress{address}, view->size)) return {};
    for (const auto& [_, pool] : m_video_pools.Records()) {
        if (image_id < pool.first_id || image_id - pool.first_id >= pool.count) continue;
        const u32 width = (pool.packed_dimensions & 0xffff) + 1;
        const u32 height = (pool.packed_dimensions >> 16) + 1;
        if (pool.layout.image_bytes != view->size ||
            pool.layout.row_bytes == 0 || pool.layout.cpu_kind < 8 ||
            pool.layout.cpu_kind > 10) return {};
        const bool gpu_mapped = std::any_of(m_video_mappings.begin(), m_video_mappings.end(),
            [image_id](const auto& entry) {
                return entry.first.second == image_id && entry.second.references != 0;
            });
        return VideoSurface{image_id, view->backing, address, width, height,
                            pool.layout, gpu_mapped};
    }
    return {};
}

// Re-check the exact allocation after rendering; guest 912/112 may retire
// the pool while FFmpeg decodes. The actual guest write and validity checks
// are serialized against pool destruction under m_native_memory_mutex.
bool IGraphicsSupervisor::WriteVideoSurface(
    u32 image_id, const VideoSurface& expected, std::span<const u8> pixels) {
    if (pixels.size() != expected.layout.image_bytes || !pixels.data()) return false;
    const std::scoped_lock lock{m_native_memory_mutex};
    const auto view = m_video_pools.Lookup(image_id);
    if (!view || view->backing != expected.backing || expected.image_id != image_id ||
        view->size != pixels.size() || !m_native_module || !m_process)
        return false;
    // A 426/427 map can change while the codec was rendering. Never write
    // pitch-linear bytes into a newly GPU-mapped block-linear allocation.
    const bool gpu_mapped = std::any_of(m_video_mappings.begin(), m_video_mappings.end(),
        [image_id](const auto& entry) {
            return entry.first.second == image_id && entry.second.references != 0;
        });
    if (gpu_mapped != expected.gpu_mapped) return false;
    const auto record = m_native_memory.Get(view->backing);
    if (!record || !record->bound || !record->guest_address ||
        view->offset > record->size || view->size > record->size - view->offset ||
        record->guest_address > std::numeric_limits<u64>::max() - view->offset ||
        record->guest_address + view->offset != expected.address)
        return false;
    auto& container = m_native_module->GetContainer();
    const auto handle = container.GetNvMapFile().GetHandle(view->backing);
    if (!handle) return false;
    Nvidia::NvCore::SessionId session_id{};
    DAddr device_address{};
    {
        // The pool owns the pin throughout this m_native_memory_mutex
        // lease. Capture the SMMU address under NvMap's unmap mutex; never
        // read it again after another thread may retire that handle.
        const std::scoped_lock handle_lock{handle->mutex};
        if (!handle->allocated || handle->native_retired ||
            handle->internal_dupes <= 0 || handle->pins <= 0 ||
            handle->size < record->size ||
            handle->address != record->guest_address || !handle->d_address ||
            view->offset > std::numeric_limits<u64>::max() - handle->d_address)
            return false;
        session_id = handle->session_id;
        device_address = handle->d_address;
    }
    const auto* session = container.GetSession(session_id);
    if (!session || session->process != m_process ||
        !m_process->GetMemory().IsValidVirtualAddressRange(
            Common::ProcessAddress{expected.address}, pixels.size())) return false;
    if (!m_process->GetMemory().WriteBlock(
            Common::ProcessAddress{expected.address}, pixels.data(), pixels.size())) return false;
    system.GPU().InvalidateRegion(device_address + view->offset, pixels.size());
    return true;
}

// 901 is the SDK video *decoder* context admission call.
// Acknowledging these without a live GPU context and NVDRV module would
// falsely advertise a usable decoder and cause later codec handle failures.
// Existing 902/905/906 still authenticate real decoder child sessions, rather
// than relying on a guessed global initialized flag shared across SDKs.
// SwitchBrew GSV 1001/1002 are VIDEO ENCODER operations, not decoder
// aliases. Eden has no NS2 encoder backend; avoid granting a decoder
// session or advertising encoder support without an implementation.
void IGraphicsSupervisor::UnavailableVideoEncoder(HLERequestContext& ctx) {
    // not implemented yet on Encore
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(Kernel::ResultNotImplemented.raw);
}

// Documented but unsupported optional services (debug, camera, encoder, Adraw,
// and system-only decoder pathways). A single fail-closed handler is sufficient:
// distinct function table entries keep every command ID and name explicit.
// Do not read undocumented request payloads, create guest objects or return Success.
void IGraphicsSupervisor::UnavailableDocumentedFeature(HLERequestContext& ctx) {
    // not implemented yet on Encore
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(Kernel::ResultNotImplemented.raw);
}

void IGraphicsSupervisor::InitializeVideoCodecContext(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    const u32 command = ctx.GetCommand();
    Result result = Kernel::ResultInvalidCombination;
    if (command == 901 && packet[0] == command + 0x10 && packet[1] == 0) {
        result = Kernel::ResultInvalidState;
        if (m_process && m_bootstrap.GpuContextReady()) {
            const auto source = system.ServiceManager().GetService<Nvidia::NVDRV>("nvdrv:s", true);
            const auto module = source ? source->GetModule() : nullptr;
            if (module) result = ResultSuccess;
        }
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

// 902/905/906 create real decoder child kernel sessions. No codec operation
// reports success until the session has initialized its actual FFmpeg owner.
void IGraphicsSupervisor::ReleaseVideoDecoderAccess(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    // libounce: root 903 has no payload and releases the state acquired by
    // the decoder creator. The client must close the creator MOVE handle first.
    if (packet[0] == 16 + 903 && packet[1] == 0) {
        result = Kernel::ResultInvalidState;
        if (m_video_decoder_access_held && m_video_decoder_creator.expired()) {
            m_video_decoder_access_held = false;
            m_video_decoder_creator.reset();
            result = ResultSuccess;
        }
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

// 902/905/906 create real decoder child kernel sessions. No codec operation
// reports success until the session has initialized its actual FFmpeg owner.
void IGraphicsSupervisor::OpenVideoDecoderSession(HLERequestContext& ctx) {
    const auto* w = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    Kernel::KClientSession* client{};
    std::weak_ptr<IGraphicsVideoDecoderSession> creator;
    const u32 cmd = ctx.GetCommand();
    // 902 has no input words; 905 carries a flag, 906 a flag and
    // library version. Reject malformed TIPC lengths before creating a
    // kernel session or reserving a service handle.
    const bool shape = cmd == 902 ? w[1] == 0 :
                       cmd == 905 ? (w[1] == 1 && w[2] <= 0xffU) :
                       cmd == 906 && w[1] == 3;
    if (w[0] == cmd + 0x10 && shape) {
        result = Kernel::ResultInvalidState;
        // libounce explicitly requires one creator per root initialization.
        // A closed creator remains reserved until root command 903 releases
        // that state, so do not reopen merely because the weak handle expired.
        if (m_process && m_bootstrap.GpuContextReady() &&
            !m_video_decoder_access_held) {
            auto owner = std::static_pointer_cast<IGraphicsSupervisor>(shared_from_this());
            try {
                auto handler = std::make_shared<IGraphicsVideoDecoderSession>(
                    system, std::move(owner), true);
                creator = handler;
                result = CreateMetadataSession(system, ctx, std::move(handler), &client);
            } catch (const std::bad_alloc&) {
                result = Kernel::ResultOutOfResource;
            }
        }
    }
    // A decoder interface is a TIPC MOVE handle, not a COPY descriptor.
    // Publish the creator reference only after the outgoing queue accepts
    // it. On host OOM, close that reference and report no guest handle.
    if (result.IsSuccess()) {
        try {
            ctx.AddMoveObject(client);
        } catch (const std::bad_alloc&) {
            client->Close(system.Kernel());
            result = Kernel::ResultOutOfResource;
        }
    }
    if (result.IsError()) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }
    // Publish the root lease only after the MOVE descriptor itself is queued.
    // Failed publication therefore cannot strand the root's 903 state.
    m_video_decoder_creator = std::move(creator);
    m_video_decoder_access_held = true;
    IPC::ResponseBuilder rb{ctx, 2, 0, 1};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::OpenVideoDecoderChildSession(HLERequestContext& ctx) {
    Kernel::KClientSession* client{};
    auto owner = std::static_pointer_cast<IGraphicsSupervisor>(shared_from_this());
    Result result = Kernel::ResultOutOfResource;
    try {
        auto child = std::make_shared<IGraphicsVideoDecoderSession>(
            system, std::move(owner), false);
        result = CreateMetadataSession(system, ctx, std::move(child), &client);
    } catch (const std::bad_alloc&) {
        result = Kernel::ResultOutOfResource;
    }
    // A decoder interface is a TIPC MOVE handle, not a COPY descriptor.
    // Publish the creator reference only after the outgoing queue accepts
    // it. On host OOM, close that reference and report no guest handle.
    if (result.IsSuccess()) {
        try {
            ctx.AddMoveObject(client);
        } catch (const std::bad_alloc&) {
            client->Close(system.Kernel());
            result = Kernel::ResultOutOfResource;
        }
    }
    if (result.IsError()) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result.raw);
        return;
    }
    IPC::ResponseBuilder rb{ctx, 2, 0, 1};
    rb.Push(result.raw);
}

// GSV 991 is the decoder-pool analogue of 1510/1291: reply with the
// required backing size and alignment BEFORE the guest allocates memory.
// Use the exact same validated pitch-linear layout that GSV 911 later
// registers; otherwise a successful size query could lead to a short
// allocation and out-of-range video writes on the GPU/decoder worker.
void IGraphicsSupervisor::CalculateDecoderImagePoolBuffer(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    const auto layout = (packet[0] == 16 + 991 && packet[1] == 17)
        ? CalculateNativeVideoImageLayout(std::span<const u32>{packet + 2, 16}, packet[18])
        : std::nullopt;
    const Result result = layout ? ResultSuccess : Kernel::ResultInvalidCombination;
    IPC::ResponseBuilder rb{ctx, 6};
    rb.Push(result.raw);
    rb.Push(layout ? static_cast<u32>(layout->total_bytes) : 0u);
    rb.Push(layout ? static_cast<u32>(layout->total_bytes >> 32) : 0u);
    // nn::codec::video::detail::ipc GSV 991: decoder backing alignment
    // is 64 * 128. This is a requirement, not a fabricated GPU VA.
    constexpr u64 DecoderPoolAlignment = 64ull * 128;
    rb.Push(layout ? static_cast<u32>(DecoderPoolAlignment) : 0u);
    rb.Push(0u);
}

void IGraphicsSupervisor::CreateVideoImagePool(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    u32 first{};
    const bool chat_pool = ctx.GetCommand() == 1211;
    const u32 expected_header = chat_pool ? 0x4cbU : 0x39fU;
    if (packet[0] == expected_header && packet[1] == 18) {
        result = Kernel::ResultInvalidState;
        if (m_bootstrap.GpuContextReady()) {
            const std::span<const u32> preference{packet + 2, 16};
            const u32 count = chat_pool ? std::max<u32>(packet[18], 1U) : packet[18];
            const auto layout = chat_pool
                ? CalculateChatCameraImageLayout(preference, count)
                : CalculateNativeVideoImageLayout(preference, count);
            result = Kernel::ResultNotImplemented;
            if (layout && (layout->image_bytes & 0xfffU) == 0 &&
                (layout->image_stride & 0xfffU) == 0) {
                const std::scoped_lock lock{m_native_memory_mutex};
                result = Kernel::ResultNotFound;
                const u32 backing = packet[19];
                const auto owned = m_native_memory.Get(backing);
                if (owned && owned->bound && m_native_module) {
                    auto& nvmap = m_native_module->GetContainer().GetNvMapFile();
                    const auto handle = nvmap.GetHandle(backing);
                    // The decoded video pool and guest NVMap handle can
                    // retire on independent service paths. Keep allocation,
                    // source extent and owner in one short handle snapshot;
                    // Duplicate(true) independently checks retirement before
                    // the pool retains its backing and physical GPU pin.
                    const auto live = handle
                        ? handle->SnapshotNativeRange(0, 0) : std::nullopt;
                    result = Kernel::ResultInvalidSize;
                    if (live && live->size >= layout->total_bytes) {
                        const auto* session =
                            m_native_module->GetContainer().GetSession(live->session_id);
                        result = Kernel::ResultInvalidHandle;
                        if (session && session->process == m_process) {
                            result = Kernel::ResultOutOfResource;
                            if (m_next_image_id &&
                                m_next_image_id + count - 1 <=
                                    std::numeric_limits<u32>::max() &&
                                m_video_pools.ImageCount() <=
                                    NativeVideoPoolLedger::MaxImages - count &&
                                handle->Duplicate(true) == Nvidia::NvResult::Success) {
                                const DAddr pinned = nvmap.PinHandle(backing, false);
                                if (pinned) {
                                    if (m_video_pools.Add(static_cast<u32>(m_next_image_id),
                                                          count, backing, live->size,
                                                          preference[2], *layout)) {
                                        first = static_cast<u32>(m_next_image_id);
                                        m_next_image_id += count;
                                        result = ResultSuccess;
                                    } else {
                                        nvmap.UnpinHandle(backing);
                                    }
                                }
                                if (result.IsError()) nvmap.FreeHandle(backing, true);
                            }
                        }
                    }
                }
            }
        }
    }
    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(result.raw);
    rb.Push(first);
}

void IGraphicsSupervisor::DestroyVideoImagePool(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    const bool chat_pool = ctx.GetCommand() == 1212;
    const u32 expected_header = chat_pool ? 0x4ccU : 0x3a0U;
    if (packet[0] == expected_header && packet[1] == 1) {
        const std::scoped_lock lock{m_native_memory_mutex};
        result = Kernel::ResultNotFound;
        // Decoder 912 retires one image handle at a time. GameChat 1212
        // destroys the complete pool by the base handle, then its SDK drops
        // the native memory separately.
        const auto pool = chat_pool ? m_video_pools.Get(packet[2])
                                    : m_video_pools.GetByImage(packet[2]);
        if (pool && m_native_module) {
            result = Kernel::ResultBusy;
            bool mapped = false;
            for (const auto& [key, mapping] : m_video_mappings) {
                const u32 image = key.second;
                const bool affected = chat_pool
                    ? image >= pool->first_id && image - pool->first_id < pool->count
                    : image == packet[2];
                if (affected) {
                    mapped = true;
                    break;
                }
            }
            if (!mapped) {
                // Keep the shared NVMap duplicate/pin alive while any decoder
                // image from this pool remains. The final 912, or the one-shot
                // 1212 pool teardown, releases it exactly once.
                if (!chat_pool && pool->remaining > 1) {
                    result = m_video_pools.RetireImage(packet[2])
                        ? ResultSuccess : Kernel::ResultInvalidState;
                } else {
                    auto& nvmap = m_native_module->GetContainer().GetNvMapFile();
                    nvmap.UnpinHandle(pool->backing);
                    const auto freed = nvmap.FreeHandle(pool->backing, true);
                    const bool retired = freed &&
                        (chat_pool ? m_video_pools.Remove(pool->first_id)
                                   : m_video_pools.RetireImage(packet[2]));
                    result = retired ? ResultSuccess : Kernel::ResultInvalidState;
                }
            }
        }
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

// 961 returns a 128-byte CPU image descriptor for a currently owned
// decoder-pool image. Never invent offsets or acknowledge a destroyed ID.
void IGraphicsSupervisor::GetCpuVideoImageDescriptor(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    std::array<u32, 32> descriptor{};
    if (packet[0] == 0x3c1 && packet[1] == 1) {
        const std::scoped_lock lock{m_native_memory_mutex};
        result = Kernel::ResultNotFound;
        if (const auto owned = m_video_pools.CpuImageDescriptor(packet[2])) {
            descriptor = *owned;
            result = ResultSuccess;
        }
    }
    IPC::ResponseBuilder rb{ctx, 34};
    rb.Push(result.raw);
    for (const u32 word : descriptor) rb.Push(word);
}

void IGraphicsSupervisor::QueryVideoGpuImage(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    std::array<u64, 16> descriptor{};
    u64 image_offset{};
    if (packet[0] == 0x1bc && packet[1] == 1) {
        const std::scoped_lock lock{m_native_memory_mutex};
        result = Kernel::ResultNotFound;
        if (const auto image = m_video_pools.Lookup(packet[2])) {
            descriptor[0] = 1;
            descriptor[1] = image->packed_dimensions;
            descriptor[4] = 0x101000001ULL;
            descriptor[5] = image->offset | (image->size << 32);
            if (image->native_gpu_layout) {
                // nn::chat::gsv native images expose layout code, block
                // height and pitch, and return the per-image backing offset.
                descriptor[0] |= u64{image->gpu_layout_code} << 32;
                descriptor[2] = u64{image->block_height_log2} |
                                (u64{image->pitch_gobs} << 32);
                image_offset = image->offset;
            }
            result = ResultSuccess;
        } else if (const auto image = m_native_images.Get(packet[2])) {
            // 429/315 native window images share the 428 query protocol
            // with decoder/chat pools. Query only the still-owned NVMap
            // extent; do not allocate a VA or claim a completed GPU draw.
            const auto native = DescribeNativeImageForQuery(*image);
            const auto owned = m_native_memory.Get(image->backing);
            if (native && owned && owned->bound && owned->guest_address &&
                image->offset <= owned->size &&
                image->size <= owned->size - image->offset &&
                m_native_module) {
                auto& container = m_native_module->GetContainer();
                const auto handle = container.GetNvMapFile().GetHandle(image->backing);
                const auto live = handle
                    ? handle->SnapshotNativeRange(image->offset, image->size)
                    : std::nullopt;
                if (live && live->size >= owned->size) {
                    const auto* session = container.GetSession(live->session_id);
                    if (session && session->process == m_process) {
                        descriptor = native->fields;
                        image_offset = native->backing_offset;
                        result = ResultSuccess;
                    }
                }
            }
        }
    }
    IPC::ResponseBuilder rb{ctx, 39};
    rb.Push(result.raw);
    rb.Push<u64>(0);
    rb.Push(image_offset);
    for (const u64 field : descriptor) rb.Push(field);
    rb.Push<u32>(0);
}

void IGraphicsSupervisor::MapVideoGpuImage(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    std::array<u64, 16> descriptor{};
    u64 address{}, size{}, second_reply{};
    if (packet[0] == 0x1ba && packet[1] == 4 && packet[3] == 1 &&
        ((packet[5] & 0xff) == 1 || (packet[5] & 0xff) == 3)) {
        result = Kernel::ResultNotFound;
        if (const auto as = FindRegisteredGpuAddressSpace(packet[4])) {
            const std::scoped_lock lock{m_native_memory_mutex};
            if (const auto image = m_video_pools.Lookup(packet[2])) {
                descriptor[0] = 1;
                descriptor[1] = image->packed_dimensions;
                descriptor[4] = 0x101000001ULL;
                descriptor[5] = image->offset | (image->size << 32);
                if (image->native_gpu_layout) {
                    descriptor[0] |= u64{image->gpu_layout_code} << 32;
                    descriptor[2] = u64{image->block_height_log2} |
                                    (u64{image->pitch_gobs} << 32);
                }
                size = image->size;
                const auto key = std::make_pair(packet[4], packet[2]);
                if (auto it = m_video_mappings.find(key); it != m_video_mappings.end()) {
                    // A recycled numeric FD is not proof of the same AS/GMMU.
                    result = Kernel::ResultInvalidState;
                    if (it->second.address_space == as) {
                        result = Kernel::ResultOutOfResource;
                        if (it->second.references != std::numeric_limits<u32>::max()) {
                            ++it->second.references;
                            address = it->second.address;
                            result = ResultSuccess;
                        }
                    }
                } else {
                    // Reserve the CPU ownership node BEFORE MapNativeImage
                    // commits a real GMMU mapping and NVMap pin. Emplacing
                    // afterwards can throw bad_alloc, orphaning a live VA
                    // that no supervisor entry knows how to retire.
                    result = Kernel::ResultOutOfResource;
                    auto staged = m_video_mappings.end();
                    try {
                        staged = m_video_mappings.try_emplace(
                            key, VideoImageMapping{as, 0, image->size, 1}).first;
                    } catch (const std::bad_alloc&) {
                        // No GMMU operation or NVMap pin has occurred.
                    }
                    if (staged != m_video_mappings.end()) {
                        const auto mapped = as->MapNativeImage(
                            image->backing, image->offset, image->size, address);
                        if (mapped == Nvidia::NvResult::Success) {
                            staged->second.address = address;
                            result = ResultSuccess;
                        } else {
                            // The driver owns its internal failure rollback.
                            // Never retain an unbound entry with address 0.
                            m_video_mappings.erase(staged);
                            address = 0;
                        }
                    }
                }
                if (result.IsSuccess()) {
                    // Lichii/Eglantine zero the descriptor pool offset once
                    // the image is mapped: the GPU address already points at
                    // this image, never at the pool base.
                    descriptor[5] &= 0xffffffff00000000ULL;
                    if (image->native_gpu_layout) {
                        // GameChat 426 returns the backing offset in its
                        // second reply, as Eglantine's generic query does.
                        second_reply = image->offset;
                    } else {
                        // Decoder images keep Eden's historical mapped ABI:
                        // second u64 is the last mapped byte.
                        second_reply = address + size - 1;
                    }
                }
            } else if (const auto native_image = m_native_images.Get(packet[2])) {
                // A 429 image is not a decoder pool, but the SDK uses the
                // same 426 command to map it in an authenticated GPU AS.
                // Never fabricate a GPU VA from its CPU/transfer address.
                const auto native = DescribeNativeImageForQuery(*native_image);
                const auto owned = m_native_memory.Get(native_image->backing);
                if (native && owned && owned->bound && owned->guest_address &&
                    native_image->offset <= owned->size &&
                    native_image->size <= owned->size - native_image->offset &&
                    m_native_module) {
                    auto& container = m_native_module->GetContainer();
                    const auto handle = container.GetNvMapFile().GetHandle(native_image->backing);
                    const auto live = handle
                        ? handle->SnapshotNativeRange(native_image->offset,
                                                      native_image->size)
                        : std::nullopt;
                    if (live && live->size >= owned->size) {
                        const auto* session = container.GetSession(live->session_id);
                        if (session && session->process == m_process) {
                            descriptor = native->fields;
                            size = native_image->size;
                            const auto key = std::make_pair(packet[4], packet[2]);
                            if (auto it = m_video_mappings.find(key);
                                it != m_video_mappings.end()) {
                                // A recycled FD must not alias an unrelated
                                // native GMMU or overrun its refcounter.
                                result = Kernel::ResultInvalidState;
                                if (it->second.address_space == as &&
                                    it->second.size == size &&
                                    it->second.references != std::numeric_limits<u32>::max()) {
                                    ++it->second.references;
                                    address = it->second.address;
                                    result = ResultSuccess;
                                }
                            } else {
                                // Publish the ownership node BEFORE mapping:
                                // MapNativeImage pins physical pages and
                                // installs real GMMU PTEs on success.
                                result = Kernel::ResultOutOfResource;
                                auto staged = m_video_mappings.end();
                                try {
                                    const auto [it, inserted] =
                                        m_video_mappings.try_emplace(
                                            key, VideoImageMapping{as, 0, size, 1});
                                    if (inserted) staged = it;
                                } catch (const std::bad_alloc&) {
                                    // No VA allocation or NvMap pin yet.
                                }
                                if (staged != m_video_mappings.end()) {
                                    const auto mapped = as->MapNativeImage(
                                        native_image->backing, native_image->offset,
                                        size, address);
                                    if (mapped == Nvidia::NvResult::Success) {
                                        staged->second.address = address;
                                        result = ResultSuccess;
                                    } else {
                                        // The AS owns its rollback/quarantine.
                                        m_video_mappings.erase(staged);
                                        address = 0;
                                    }
                                }
                            }
                            if (result.IsSuccess())
                                second_reply = native->backing_offset;
                        }
                    }
                }
            }
        }
    }
    IPC::ResponseBuilder rb{ctx, 39};
    rb.Push(result.raw);
    rb.Push(address);
    rb.Push(second_reply);
    for (const u64 field : descriptor) rb.Push(field);
    rb.Push<u32>(0);
}

void IGraphicsSupervisor::UnmapVideoGpuImage(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    if (packet[0] == 0x1bb && packet[1] == 6) {
        const auto as = FindRegisteredGpuAddressSpace(packet[3]);
        const auto key = std::make_pair(packet[3], packet[2]);
        const u64 address = NativeU64(packet, 4);
        const u64 end = NativeU64(packet, 6);
        // Only a final image reference can unmap the GMMU and release its
        // physical NVMap pin. The prior GPU queue MUST retire first; waiting
        // with m_native_memory_mutex held can deadlock presentation callbacks.
        // Capture the ownership shape under the lock, then revalidate after
        // the drain so a second unmap cannot drop an unretired pin.
        bool may_retire = false;
        if (as) {
            const std::scoped_lock preflight{m_native_memory_mutex};
            const auto it = m_video_mappings.find(key);
            may_retire = it != m_video_mappings.end() &&
                it->second.address_space == as && it->second.address == address &&
                it->second.size > 0 && end >= address &&
                end - address == it->second.size - 1 &&
                it->second.references == 1;
        }
        bool retired = false;
        if (may_retire && system.IsPoweredOn() && !system.IsShuttingDown()) {
#ifdef PS5_NATIVE
            retired = system.GPU().TryRetireNativeMappings();
#else
            system.GPU().WaitForIdle();
            retired = true;
#endif
        }

        const std::scoped_lock lock{m_native_memory_mutex};
        result = Kernel::ResultNotFound;
        const auto it = m_video_mappings.find(key);
        if (as && it != m_video_mappings.end() &&
            it->second.address_space == as && it->second.address == address &&
            it->second.size > 0 && end >= address &&
            end - address == it->second.size - 1) {
            result = ResultSuccess;
            if (it->second.references == 1) {
                if (!retired || !system.IsPoweredOn() || system.IsShuttingDown()) {
                    // A parked GPU list, an abandoned drain, or a changing
                    // mapping/shutdown state is not a retirement receipt.
                    // Keep the mapping and its NVMap pin for a later retry
                    // (or the ordered system teardown).
                    result = Kernel::ResultBusy;
                } else {
                    result = it->second.address_space->UnmapNative4K(
                        address, it->second.size) == Nvidia::NvResult::Success
                        ? ResultSuccess : Kernel::ResultInvalidState;
                    if (result.IsSuccess()) m_video_mappings.erase(it);
                }
            } else {
                --it->second.references;
            }
        }
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

// Image IDs are real logical resources: each holds one NVMap internal
// duplicate on a previously bound guest allocation. Creating an ID does
// not claim that a host Vulkan image has been instantiated.
void IGraphicsSupervisor::CreateNativeImage(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    u32 id{};
    if (packet[0] == 0x1bd && packet[1] == 18) {
        result = Kernel::ResultInvalidState;
        if (m_bootstrap.GpuContextReady()) {
            const std::span<const u32> preferences{packet + 2, 16};
            const u32 count = std::max<u32>(packet[18], 1);
            const auto requirements = ::Service::AM::CalculateNativeImageRequirements(preferences, count);
            result = Kernel::ResultNotImplemented;
            if (requirements) {
                const std::scoped_lock lock{m_native_memory_mutex};
                result = Kernel::ResultNotFound;
                const u32 backing = packet[19];
                const auto owned = m_native_memory.Get(backing);
                if (owned && owned->bound && m_native_module) {
                    auto& nvmap = m_native_module->GetContainer().GetNvMapFile();
                    const auto handle = nvmap.GetHandle(backing);
                    // The GSV image ledger and NvMap each have their own
                    // lock. Snapshot the page extent and retirement state
                    // atomically; Duplicate(true) independently revalidates
                    // liveness before any image ID is published.
                    const auto live = handle
                        ? handle->SnapshotNativeRange(0, 0) : std::nullopt;
                    result = Kernel::ResultInvalidSize;
                    if (live && live->size >= requirements->size) {
                        result = Kernel::ResultOutOfResource;
                        if (count && count <= NativeImageLedger::MaxEntries - m_native_images.Count() &&
                            m_next_image_id && m_next_image_id + count - 1 <= std::numeric_limits<u32>::max()) {
                            // The SDK derives each image handle as base + i
                            // (Lichii 0288882f, NX2_NOTES). One backing ref
                            // per member keeps 430 and teardown symmetric.
                            u32 duplicated{};
                            for (; duplicated < count; ++duplicated)
                                if (handle->Duplicate(true) != Nvidia::NvResult::Success) break;
                            if (duplicated == count) {
                                try {
                                    if (const auto created = m_native_images.Create(
                                            backing, live->size, *requirements, preferences,
                                            static_cast<u32>(m_next_image_id), count)) {
                                        id = *created;
                                        m_next_image_id += count;
                                        result = ResultSuccess;
                                    }
                                } catch (const std::bad_alloc&) {
                                    result = Kernel::ResultOutOfResource;
                                }
                            }
                            // The ledger rolls back partial publication on
                            // allocation failure; release ONLY our duplicates.
                            if (result.IsError())
                                while (duplicated != 0) {
                                    --duplicated;
                                    nvmap.FreeHandle(backing, true);
                                }
                        }
                    }
                }
            }
        }
    }
    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(result.raw);
    rb.Push(id);
}

void IGraphicsSupervisor::ConfigureNativeWindowImagePool(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    const bool create = ctx.GetCommand() == 315;
    Result result = Kernel::ResultInvalidCombination;
    if (packet[0] == (create ? 0x14bU : 0x14aU) &&
        packet[1] == (create ? 2U : 1U)) {
        const std::scoped_lock lock{m_native_memory_mutex};
        result = Kernel::ResultNotFound;
        if (m_native_images.Get(packet[2])) {
            const u32 count = create ? packet[3] : 0;
            result = m_native_images.ConfigureWindowPool(packet[2], count, create)
                ? ResultSuccess : Kernel::ResultInvalidState;
        }
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}

void IGraphicsSupervisor::DestroyNativeImage(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    Result result = Kernel::ResultInvalidCombination;
    if (packet[0] == 0x1be && packet[1] == 1) {
        const std::scoped_lock lock{m_native_memory_mutex};
        result = Kernel::ResultNotFound;
        const auto image = m_native_images.Get(packet[2]);
        if (image && m_native_module && !image->window_pool) {
            // The final 430 cannot retire backing while 426 still owns a
            // real GMMU map and physical pin. Require the exact 427 release.
            const bool mapped = std::any_of(
                m_video_mappings.begin(), m_video_mappings.end(),
                [id = packet[2]](const auto& entry) {
                    return entry.first.second == id;
                });
            result = mapped ? Kernel::ResultBusy : Kernel::ResultInvalidState;
            if (!mapped) {
                const auto freed = m_native_module->GetContainer().GetNvMapFile().FreeHandle(
                    image->backing, true);
                if (freed && m_native_images.Destroy(packet[2]))
                    result = ResultSuccess;
            }
        }
    }
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(result.raw);
}


void IGraphicsSupervisor::CalculateFeatureImagePoolRequirements(HLERequestContext& ctx) {
    const auto* packet = ctx.CommandBuffer();
    const std::span<const u32> preference{packet + 2, 16};
    std::optional<NativeImageRequirements> request;
    if (packet[1] == 17) {
        request = CalculateFeatureImageRequirements(preference, packet[18]);
        if (!request) {
            request = CalculateChatRequiredBufferRequirements(preference, packet[18]);
        }
    }
    const Result result = request ? ResultSuccess : Kernel::ResultInvalidCombination;
#ifdef PS5_NATIVE
    // MKW calls GSV 1291 while its loading screen stalls. Report the exact
    // observed request once per bounded call so a new format or count can be
    // compared without logging every successful frame request.
    static std::atomic<unsigned> feature_pool_reports{0};
    const auto report_index =
        feature_pool_reports.fetch_add(1, std::memory_order_relaxed) + 1;
    if (report_index <= 32 || (report_index & (report_index - 1)) == 0) {
        std::fprintf(stderr,
                     "EDEN_NS2_GSV_FEATURE_POOL n=%u cmd=%u words=%u pref="
                     "%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x,"
                     "%08x,%08x,%08x,%08x,%08x,%08x,%08x,%08x count=%u "
                     "ok=%u size=%llx align=%llx\n",
                     report_index, packet[0], packet[1],
                     preference[0], preference[1], preference[2], preference[3],
                     preference[4], preference[5], preference[6], preference[7],
                     preference[8], preference[9], preference[10], preference[11],
                     preference[12], preference[13], preference[14], preference[15],
                     packet[18], static_cast<unsigned>(request.has_value()),
                     static_cast<unsigned long long>(request ? request->size : 0),
                     static_cast<unsigned long long>(request ? request->alignment : 0));
    }
#endif
    IPC::ResponseBuilder rb{ctx, 6};
    rb.Push(result.raw);
    rb.Push(request ? static_cast<u32>(request->size) : 0u);
    rb.Push(request ? static_cast<u32>(request->size >> 32) : 0u);
    rb.Push(request ? static_cast<u32>(request->alignment) : 0u);
    rb.Push(request ? static_cast<u32>(request->alignment >> 32) : 0u);
}

static std::optional<NativeImageRequirements> ParseNativeImageSizingRequest(
    HLERequestContext& ctx) {
    // 435/1510 only size storage. They must not inherit 429's publication
    // whitelist: NVN needs a non-zero bounded layout before it can create the
    // window/image objects that 429 validates against real NVMap backing.
    const u32* const data = ctx.CommandBuffer();
    if (data[1] != 17) return {};
    return CalculateNativeImageSizingRequirements(
        std::span<const u32>{data + 2, 16}, data[18]);
}
void IGraphicsSupervisor::CalculateNativeImageSize(HLERequestContext& ctx) {
    const auto request = ParseNativeImageSizingRequest(ctx);
    const Result result = request ? ResultSuccess : Kernel::ResultInvalidCombination;
    IPC::ResponseBuilder rb{ctx, 4};
    rb.Push(result.raw);
    rb.Push(request ? static_cast<u32>(request->size) : 0u);
    rb.Push(request ? static_cast<u32>(request->size >> 32) : 0u);
}
void IGraphicsSupervisor::CalculateNativeImageRequirements(HLERequestContext& ctx) {
    const auto request = ParseNativeImageSizingRequest(ctx);
    const Result result = request ? ResultSuccess : Kernel::ResultInvalidCombination;
    IPC::ResponseBuilder rb{ctx, 6};
    rb.Push(result.raw);
    rb.Push(request ? static_cast<u32>(request->size) : 0u);
    rb.Push(request ? static_cast<u32>(request->size >> 32) : 0u);
    rb.Push(request ? static_cast<u32>(request->alignment) : 0u);
    rb.Push(request ? static_cast<u32>(request->alignment >> 32) : 0u);
}
} // namespace Service::AM
