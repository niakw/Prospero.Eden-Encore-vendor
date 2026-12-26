#include "gpu_failure.h"
#include <glad/glad.h>
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <list>
#include <memory>
#include <mutex>
#include <utility>

#include "common/assert.h"
#include "common/settings.h"
#include "common/settings_enums.h"
#include "core/core.h"
#ifdef PS5_NATIVE
#include "core/native_renderer_lifetime.h"
#endif
#include "core/core_timing.h"
#include "core/gpu_dirty_memory_manager.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/graphics_context.h"
#include "core/hle/service/nvdrv/nvdata.h"
#include "core/perf_stats.h"
#include "video_core/cdma_pusher.h"
#include "video_core/control/channel_state.h"
#include "video_core/control/scheduler.h"
#include "video_core/dma_pusher.h"
#include "video_core/engines/fermi_2d.h"
#include "video_core/engines/kepler_compute.h"
#include "video_core/engines/kepler_memory.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/engines/maxwell_dma.h"
#include "video_core/gpu.h"
#include "video_core/due_composites.h"
#include "video_core/gpu_thread.h"
#include "video_core/host1x/host1x.h"
#include "video_core/host1x/syncpoint_manager.h"
#include "video_core/memory_manager.h"
#include "video_core/renderer_base.h"
#include "video_core/shader_notify.h"

#if defined(PS5_NATIVE) && defined(EDEN_NS2_GUEST_COUNTER)
#include "encore/guest_counter_policy.h"
#endif

namespace Tegra {

namespace {
constexpr u64 GpuClockMultiplier(Settings::GpuClock clock) {
    switch (clock) {
    case Settings::GpuClock::Boost:
        return 256;
    case Settings::GpuClock::Overclock:
        return 512;
    default:
        return 1;
    }
}
} // Anonymous namespace

struct GPU::Impl {
    explicit Impl(Core::System& system_, bool is_async_, bool use_nvdec_)
        : system{system_}
        , use_nvdec{use_nvdec_}
        , shader_notify()
        , is_async{is_async_}
        , gpu_thread{system_}
    {}

    ~Impl() {
        // Eglantine #462, adapted to PS5 OpenGL: a renderer destructor can
        // still touch channel-owned Maxwell dirty flags. Keep them alive.
        NotifyShutdown();
        gpu_thread.Stop();
        // Host1x outlives this GPU owner during PS5 teardown. Deregister
        // every unresolved guest-fence callback, waiting for callbacks
        // already executing, before any renderer or counter is destroyed.
        CancelCompositeGuestActions();
        if (renderer && Settings::IsOpenGL()) {
            renderer->Context().MakeCurrent();
            glFinish();
        }
        // GPU work is joined; service-owned GMMUs can still unmap later.
#ifdef PS5_NATIVE
        if (renderer) ::Eden::NativeRendererLifetime::RetireMappingCallbacks();
#endif
        renderer.reset();
    }

    // The NVDRV service creates channels while the GPU worker binds and retires them.
    // Protect only registry operations; never hold this mutex over scheduler or renderer calls.
    std::shared_ptr<Control::ChannelState> FindChannel(s32 channel_id) {
        std::scoped_lock lock{channel_mutex};
        const auto it = channels.find(channel_id);
        return it == channels.end() ? nullptr : it->second;
    }

    // Caller owns channel_mutex, including allocation of the next bind ID.
    std::shared_ptr<Control::ChannelState> CreateChannel(s32 channel_id) {
        auto channel_state = std::make_shared<Tegra::Control::ChannelState>(channel_id);
        channels.emplace(channel_id, channel_state);
        return channel_state;
    }

    void BindChannel(s32 channel_id) {
        if (bound_channel != channel_id) {
            const auto owner = FindChannel(channel_id);
            ASSERT(owner);
            bound_channel = channel_id;
            current_channel = owner.get();
            renderer->ReadRasterizer()->BindChannel(*current_channel);
        }
    }

    std::shared_ptr<Control::ChannelState> AllocateChannel() {
        std::scoped_lock lock{channel_mutex};
        return CreateChannel(new_channel_id++);
    }

    void InitChannel(Control::ChannelState& to_init, u64 program_id) {
        to_init.Init(system, program_id);
        to_init.BindRasterizer(renderer->ReadRasterizer());
        renderer->ReadRasterizer()->InitializeChannel(to_init);
        // Never publish an owner until its payload AND rasterizer state are ready.
        // The strict scheduler rejects empty payloads; GPU work must not race
        // the rasterizer's native per-channel initialization either.
        const auto owner = FindChannel(to_init.bind_id);
        ASSERT(owner.get() == &to_init);
        scheduler.DeclareChannel(owner);
    }

    void InitAddressSpace(Tegra::MemoryManager& memory_manager) {
        memory_manager.BindRasterizer(renderer->ReadRasterizer());
    }

    void ReleaseChannel(Control::ChannelState& to_release) {
#if defined(PS5_NATIVE)
        // TickWork also runs inside draws, under Scheduler::Push's shared
        // epoch lease and GPU execution mutex. RetireChannel needs both
        // locks exclusively. Queue a distinct, blocking FIFO worker command
        // instead: it runs after the earlier dispatches and releases.
        const s32 channel_id = to_release.bind_id;
        const auto owner = FindChannel(channel_id);
        if (owner.get() != &to_release)
            return;
        gpu_thread.RetireChannelAtBoundary([this, channel_id, owner] {
            if (FindChannel(channel_id) != owner)
                return; // An old FD cannot retire a reused channel ID.
            scheduler.RetireChannel(owner.get());
            if (current_channel == owner.get()) {
                current_channel = nullptr;
                bound_channel = -1;
            }
            if (owner->initialized)
                renderer->ReadRasterizer()->ReleaseChannel(owner->bind_id);
            // No scheduler or renderer calls while holding the registry lock.
            std::scoped_lock lock{channel_mutex};
            const auto it = channels.find(channel_id);
            if (it != channels.end() && it->second == owner)
                channels.erase(it);
        }, is_async);
#else
        // Host/non-PS5 scheduler has no native epoch-retirement API.
        // Preserve its original behavior; no platform-wide ABI change.
        UNIMPLEMENTED();
#endif
    }

    /// Binds a renderer to the GPU.
    void BindRenderer(std::unique_ptr<VideoCore::RendererBase> renderer_) {
        renderer = std::move(renderer_);
        system.Host1x().memory_manager.BindInterface(renderer->ReadRasterizer());
        system.Host1x().gmmu_manager.BindRasterizer(renderer->ReadRasterizer());
#ifdef PS5_NATIVE
        ::Eden::NativeRendererLifetime::ActivateMappingCallbacks();
#endif
    }

    /// Flush all current written commands into the host GPU for execution.
    void FlushCommands() {
        renderer->ReadRasterizer()->FlushCommands();
    }

    /// Synchronizes CPU writes with Host GPU memory.
    void InvalidateGPUCache() {
#if defined(PS5_NATIVE)
        // Maxwell issues this barrier very frequently, including frames with
        // no guest CPU writes. Avoid allocating a vector/function and taking
        // every dirty-manager gather lock when no manager can contribute.
        // A Collect racing after this acquire load is ordered after this
        // barrier and remains visible to the next invalidation.
        bool may_have_pending = false;
        for (const auto& manager : system.GetGPUDirtyMemoryManager()) {
            if (manager.MayHavePending()) {
                may_have_pending = true;
                break;
            }
        }
        if (!may_have_pending) {
            return;
        }
#endif
        std::vector<std::pair<DAddr, u64>> writes;
        std::function<void(PAddr, size_t)> callback_writes(
            [&writes](PAddr address, size_t size) { writes.emplace_back(address, size); });
        system.GatherGPUDirtyMemory(callback_writes);
        if (!writes.empty()) renderer->ReadRasterizer()->OnCacheInvalidations(writes);
    }

    void ForEachPendingCpuWrite(const std::function<void(DAddr, size_t)>& callback) {
        for (auto& manager : system.GetGPUDirtyMemoryManager()) manager.ForEachPending(callback);
    }

    /// Signal the ending of command list.
    void OnCommandListEnd() {
        renderer->ReadRasterizer()->ReleaseFences(false);
        Settings::UpdateGPUAccuracy();
    }

    /// Request a host GPU memory flush from the CPU.
    template <typename Func>
    [[nodiscard]] u64 RequestSyncOperation(Func&& action) {
        std::unique_lock lck{sync_request_mutex};
        if (sync_requests_stopped) return CurrentSyncRequestFence();
        sync_requests.emplace_back(std::forward<Func>(action));
        return ++last_sync_fence;
    }

    /// Obtains current flush request fence id.
    [[nodiscard]] u64 CurrentSyncRequestFence() const {
        return current_sync_fence.load(std::memory_order_acquire);
    }

    // GPU work is serviced on a separate worker. If that worker exits after
    // a fatal exception without advancing the fence, the original unbounded
    // condition-variable wait would strand this CPU thread indefinitely.
    // Normal requests still sleep on sync_request_cv and wake immediately
    // when TickWork acknowledges their fence; polling is only a failure guard.
    void WaitForSyncOperation(const u64 fence) {
        std::unique_lock lck{sync_request_mutex};
        while (!sync_requests_stopped && CurrentSyncRequestFence() < fence) {
            if (auto failure = ::Eden::PeekGpuFailure())
                std::rethrow_exception(failure);
            sync_request_cv.wait_for(lck, std::chrono::milliseconds(100));
        }
        // Observing the error must not consume it: other CPU readers can be
        // waiting for different GPU fences from the same failed title.
        if (auto failure = ::Eden::PeekGpuFailure())
            std::rethrow_exception(failure);
    }


    void WaitForIdle() {
        const u64 fence = RequestSyncOperation([] {});
        gpu_thread.TickGPU(is_async);
        WaitForSyncOperation(fence);
    }

#ifdef PS5_NATIVE
    bool TryRetireNativeMappings() {
        // This synchronous IPC path must not join its own GPU worker.
        if (VideoCommon::GPUThread::IsWorkerThread() ||
            shutting_down.load(std::memory_order_acquire)) {
            return false;
        }
        // A stopped queue can abandon a command without executing it.
        // Own the receipt independently of the caller; never infer success
        // from the return of the blocking queue operation alone.
        auto retired = std::make_shared<std::atomic_bool>(false);
        gpu_thread.RetireChannelAtBoundary([this, retired] {
            if (shutting_down.load(std::memory_order_acquire) ||
                scheduler.HasPendingNativeChannels()) {
                return;
            }
            // Native Vulkan's forced fence is non-stubbed and waits for
            // actual backend retirement, independent of guest fence policy.
            renderer->ReadRasterizer()->ReleaseFences(true);
            retired->store(true, std::memory_order_release);
        }, is_async);
        return retired->load(std::memory_order_acquire) &&
               !shutting_down.load(std::memory_order_acquire);
    }
#endif

    /// Tick pending requests within the GPU.
    void TickWork() {
        // Skip the mutex on the common draw path with no queued sync work.
        // Keep the existing bounded snapshot drain and shutdown protocol.
        if (last_sync_fence.load(std::memory_order_acquire) ==
            current_sync_fence.load(std::memory_order_acquire)) {
            return;
        }
        std::unique_lock lck{sync_request_mutex};
        for (auto remaining = sync_requests.size(); remaining != 0; --remaining) {
            auto request = std::move(sync_requests.front());
            sync_requests.pop_front();
            lck.unlock();
            request();
            current_sync_fence.fetch_add(1, std::memory_order_release);
            lck.lock();
            sync_request_cv.notify_all();
        }
    }

    [[nodiscard]] u64 GetTicks() const {
#if defined(PS5_NATIVE) && defined(EDEN_NS2_GUEST_COUNTER)
        // The reviewed ExeFS loader selects the guest counter from NPDM
        // before the first guest JIT instruction. Native Ampere reports
        // and CPU/GPU calibration are in nanoseconds, not the Maxwell
        // 614.4-MHz GPU-tick domain. This switch is shared across titles:
        // when an NS1 program is selected again, SelectProgram(false)
        // restores the original tick units without a title-specific hack.
        if (Eden::GuestCounter::Rate() == Eden::GuestCounter::Switch2Hz) {
            const auto elapsed_ns = system.CoreTiming().GetGlobalTimeNs().count();
            return elapsed_ns > 0 ? static_cast<u64>(elapsed_ns) : 0ULL;
        }
#endif
        const u64 gpu_tick = system.CoreTiming().GetGPUTicks();
        return gpu_tick / GpuClockMultiplier(Settings::values.gpu_clock.GetValue());
    }

    void RendererFrameEndNotify() {
        system.GetPerfStats().EndGameFrame();
    }

    /// Performs any additional setup necessary in order to begin GPU emulation.
    /// This can be used to launch any necessary threads and register any necessary
    /// core timing events.
    void Start() {
        Settings::UpdateGPUAccuracy();
        gpu_thread.StartThread(*renderer, renderer->Context(), scheduler);
    }

    void NotifyShutdown() {
        {
            std::unique_lock lk{sync_mutex};
            shutting_down.store(true, std::memory_order::relaxed);
            sync_cv.notify_all();
        }
        gpu_thread.Stop();
        {
            std::lock_guard lock{sync_request_mutex};
            sync_requests.clear();
            sync_requests_stopped = true;
        }
        sync_request_cv.notify_all();
    }

    /// Obtain the CPU Context
    void ObtainContext() {
        if (!cpu_context) {
            cpu_context = renderer->GetRenderWindow().CreateSharedContext();
        }
        cpu_context->MakeCurrent();
    }

    /// Release the CPU Context
    void ReleaseContext() {
        cpu_context->DoneCurrent();
    }

    /// Push GPU command entries to be processed
    void PushGPUEntries(s32 channel, Tegra::CommandList&& entries) {
        gpu_thread.SubmitList(channel, std::move(entries), is_async);
    }

    /// Notify rasterizer that any caches of the specified region should be flushed to Switch memory
    void FlushRegion(DAddr addr, u64 size) {
        gpu_thread.FlushRegion(addr, size, is_async);
    }

    VideoCore::RasterizerDownloadArea OnCPURead(DAddr addr, u64 size) {
        auto raster_area = renderer->ReadRasterizer()->GetFlushArea(addr, size);
        if (raster_area.preemtive) {
            return raster_area;
        }
        raster_area.preemtive = true;
        const u64 fence = RequestSyncOperation([this, raster_area]() {
            // Apply collected guest writes on the GPU owner before publishing readback.
            InvalidateGPUCache();
            renderer->ReadRasterizer()->FlushRegion(raster_area.start_address, raster_area.end_address - raster_area.start_address);
        });
        gpu_thread.TickGPU(is_async);
        WaitForSyncOperation(fence);
        return raster_area;
    }

    /// Notify rasterizer that any caches of the specified region should be invalidated
    void InvalidateRegion(DAddr addr, u64 size) {
        gpu_thread.InvalidateRegion(addr, size);
    }

    bool OnCPUWrite(DAddr addr, u64 size) {
        return renderer->ReadRasterizer()->OnCPUWrite(addr, size);
    }

    /// Notify rasterizer that any caches of the specified region should be flushed and invalidated
    void FlushAndInvalidateRegion(DAddr addr, u64 size) {
        gpu_thread.FlushAndInvalidateRegion(addr, size, is_async);
    }

    // Host1x may reach the final fence on a CDMA, NVDEC or service thread.
    // These threads must only hand a present to the GPU scheduler owner;
    // never execute RendererVulkan::Composite on the signaling thread.
    void CompositeOnOwner(const VideoCommon::DueComposites::Layers& layers,
                          const std::shared_ptr<std::atomic_bool>& submitted) {
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> owner_enter{};
            const u32 n = owner_enter.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 8 || (n & (n - 1)) == 0)
                std::fprintf(stderr,
                    "EDEN_NATIVE_COMPOSITE_OWNER count=%u layers=%zu worker=%u shutdown=%u\n",
                    n, layers.size(),
                    VideoCommon::GPUThread::IsWorkerThread() ? 1u : 0u,
                    shutting_down.load(std::memory_order_acquire) ? 1u : 0u);
        }
#endif
        if (shutting_down.load(std::memory_order_acquire)) return;
        const auto composite = [this](const VideoCommon::DueComposites::Layers& ready) {
#ifdef PS5_NATIVE
            {
                static std::atomic<u32> owner_run{};
                const u32 n = owner_run.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 8 || (n & (n - 1)) == 0)
                    std::fprintf(stderr,
                        "EDEN_NATIVE_COMPOSITE_RUN count=%u layers=%zu\n",
                        n, ready.size());
            }
#endif
            renderer->Composite(ready);
        };
        due_composites.Reached(
            layers, VideoCommon::GPUThread::IsWorkerThread(), composite,
            [this, composite] {
#ifdef PS5_NATIVE
                {
                    static std::atomic<u32> owner_defer{};
                    const u32 n = owner_defer.fetch_add(1, std::memory_order_relaxed) + 1;
                    if (n <= 8 || (n & (n - 1)) == 0)
                        std::fprintf(stderr,
                            "EDEN_NATIVE_COMPOSITE_DEFER count=%u\n", n);
                }
#endif
                if (shutting_down.load(std::memory_order_acquire)) return;
                (void)RequestSyncOperation([this, composite] {
                    due_composites.Run(composite);
                });
                // A service-thread fence may be the only pending GPU work.
                gpu_thread.TickGPU(true);
            }, [submitted] {
                submitted->store(true, std::memory_order_release);
            });
    }

    struct GuestCompositeAction {
        u32 syncpoint{};
        Host1x::SyncpointManager::ActionHandle handle{};
        std::shared_ptr<std::atomic_bool> completed;
        // The GPU owner's completion can precede the Host1x signaling
        // thread returning from its callback. Keep cancellation ownership
        // until that thread no longer touches this Impl.
        std::shared_ptr<std::atomic_bool> callback_returned;
    };

    // Do not retain completed registrations or their captured framebuffer
    // references throughout a long NS1/NS2 session.
    void PruneCompletedCompositeGuestActions() {
        std::scoped_lock lk{composite_action_mutex};
        std::erase_if(composite_actions, [](const GuestCompositeAction& action) {
            return action.completed->load(std::memory_order_acquire) &&
                   action.callback_returned->load(std::memory_order_acquire);
        });
    }

    void CancelCompositeGuestActions() {
        std::list<GuestCompositeAction> retired;
        {
            std::scoped_lock lk{composite_action_mutex};
            retired.splice(retired.end(), composite_actions);
        }
        // Never hold the owner mutex while Host1x waits for a running
        // callback; it can be the thread which finishes the composite.
        auto& sync = system.Host1x().GetSyncpointManager();
        for (const auto& action : retired) {
            sync.DeregisterGuestAction(action.syncpoint, action.handle);
        }
    }

    void TrackCompositeGuestAction(Host1x::SyncpointManager& sync,
                                   u32 syncpoint, u64 handle,
                                   const std::shared_ptr<std::atomic_bool>& submitted,
                                   const std::shared_ptr<std::atomic_bool>& callback_returned) {
        if (handle == 0) return; // action ran inline and has no outstanding owner
        try {
            std::scoped_lock lk{composite_action_mutex};
            composite_actions.push_back({syncpoint, handle, submitted, callback_returned});
        } catch (...) {
            // Registration succeeded, but tracking could not allocate:
            // cancel before propagating OOM or the callback would keep
            // a dangling capture of this GPU owner.
            sync.DeregisterGuestAction(syncpoint, handle);
            throw;
        }
    }

    void RequestComposite(std::vector<Tegra::FramebufferConfig>&& layers, std::vector<Service::Nvidia::NvFence>&& fences) {
        const auto submitted = std::make_shared<std::atomic_bool>(false);
        const size_t num_fences{fences.size()};
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> request_trace{};
            const u32 n = request_trace.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 8 || (n & (n - 1)) == 0) {
                std::fprintf(stderr,
                    "EDEN_NATIVE_COMPOSITE_REQUEST count=%u layers=%zu fences=%zu\n",
                    n, layers.size(), num_fences);
                const size_t fence_limit = (std::min)(num_fences, size_t{8});
                for (size_t i = 0; i < fence_limit; ++i)
                    std::fprintf(stderr,
                        "EDEN_NATIVE_COMPOSITE_FENCE count=%u idx=%zu id=%d value=%u\n",
                        n, i, static_cast<int>(fences[i].id),
                        static_cast<unsigned>(fences[i].value));
            }
        }
#endif
        size_t current_request_counter{};
        if (num_fences != 0) {
            std::unique_lock<std::mutex> lk(request_swap_mutex);
            if (free_swap_counters.empty()) {
                current_request_counter = request_swap_counters.size();
                request_swap_counters.emplace_back(num_fences);
            } else {
                current_request_counter = free_swap_counters.front();
                request_swap_counters[current_request_counter] = num_fences;
                free_swap_counters.pop_front();
            }
        }
        pending_composite_fence = RequestSyncOperation(
            [this, current_request_counter, num_fences, submitted, composite_layers = std::move(layers),
             composite_fences = std::move(fences)] {
                if (num_fences == 0) {
                    CompositeOnOwner(composite_layers, submitted);
                    return;
                }
                auto& syncpoint_manager = system.Host1x().GetSyncpointManager();
                const auto executer = [this, current_request_counter, submitted, composite_layers]() {
                    {
                        std::unique_lock<std::mutex> lk(request_swap_mutex);
                        if (--request_swap_counters[current_request_counter] != 0) {
                            return;
                        }
                        free_swap_counters.push_back(current_request_counter);
                    }
                    CompositeOnOwner(composite_layers, submitted);
                };
                for (size_t i = 0; i < num_fences; i++) {
                    const auto id = composite_fences[i].id;
                    const auto callback_returned = std::make_shared<std::atomic_bool>(false);
                    const auto handle = syncpoint_manager.RegisterGuestAction(
                        id, composite_fences[i].value, [executer, callback_returned] {
                            executer();
                            // The final operation on the signaling thread:
                            // only now may a nonblocking VSync drop the handle.
                            callback_returned->store(true, std::memory_order_release);
                        });
#ifdef PS5_NATIVE
                    {
                        static std::atomic<u32> fence_register{};
                        const u32 n = fence_register.fetch_add(1, std::memory_order_relaxed) + 1;
                        if (n <= 8 || (n & (n - 1)) == 0)
                            std::fprintf(stderr,
                                "EDEN_NATIVE_COMPOSITE_REG count=%u idx=%zu id=%d handle=%llu\n",
                                n, i, static_cast<int>(id),
                                static_cast<unsigned long long>(handle));
                    }
#endif
                    TrackCompositeGuestAction(syncpoint_manager, id, handle, submitted,
                                              callback_returned);
                }
            });
        pending_composite_completion = submitted;
        gpu_thread.TickGPU(is_async);
    }

    // Do not block VSync while a previous GPU composite is still executing.
    // The pending fence remains owned by the GPU: callers must not release
    // acquired GraphicBuffers or queue another composite until it completes.
    bool TryWaitForComposite() {
        const u64 fence = pending_composite_fence;
        if (fence == 0) {
            return true;
        }
        if (shutting_down.load(std::memory_order_relaxed)) {
            pending_composite_completion.reset();
            pending_composite_fence = 0;
            return true;
        }
        if (CurrentSyncRequestFence() < fence) {
#ifdef PS5_NATIVE
            {
                static std::atomic<u32> wait_fence_trace{};
                const u32 n = wait_fence_trace.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 8 || (n & (n - 1)) == 0)
                    std::fprintf(stderr,
                        "EDEN_NATIVE_COMPOSITE_WAIT count=%u reason=fence current=%llu fence=%llu\n",
                        n,
                        static_cast<unsigned long long>(CurrentSyncRequestFence()),
                        static_cast<unsigned long long>(fence));
            }
#endif
            return false;
        }
        // Already completed; retain WaitForSyncOperation's native failure
        // propagation contract without parking the VSync owner in a GPU wait.
        WaitForSyncOperation(fence);
        // Both the producer fence and the actual Vulkan blit must complete.
        // Never block the VSync owner or manufacture GPU progress.
        if (!pending_composite_completion ||
            !pending_composite_completion->load(std::memory_order_acquire) ||
            !renderer->IsCompositeGpuComplete()) {
#ifdef PS5_NATIVE
            {
                static std::atomic<u32> wait_completion_trace{};
                const u32 n = wait_completion_trace.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 8 || (n & (n - 1)) == 0) {
                    const bool has_completion = pending_composite_completion != nullptr;
                    const bool submitted = has_completion &&
                        pending_composite_completion->load(std::memory_order_acquire);
                    const bool gpu_complete = renderer->IsCompositeGpuComplete();
                    std::fprintf(stderr,
                        "EDEN_NATIVE_COMPOSITE_WAIT count=%u reason=completion has=%u submitted=%u gpu_complete=%u fence=%llu\n",
                        n, has_completion ? 1u : 0u, submitted ? 1u : 0u,
                        gpu_complete ? 1u : 0u, static_cast<unsigned long long>(fence));
                }
            }
#endif
            return false;
        }
        pending_composite_completion.reset();
        pending_composite_fence = 0;
        PruneCompletedCompositeGuestActions();
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> wait_done_trace{};
            const u32 n = wait_done_trace.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 8 || (n & (n - 1)) == 0)
                std::fprintf(stderr,
                    "EDEN_NATIVE_COMPOSITE_DONE count=%u fence=%llu\n",
                    n, static_cast<unsigned long long>(fence));
        }
#endif
        return true;
    }

    void WaitForComposite() {
        const u64 fence = pending_composite_fence;
        if (fence == 0) {
            return;
        }
        pending_composite_fence = 0;
        if (shutting_down.load(std::memory_order_relaxed)) {
            return;
        }
        WaitForSyncOperation(fence);
    }

    std::vector<u8> GetAppletCaptureBuffer() {
        // Shutdown or a worker failure can end the wait before the queued
        // callback runs. Its result must not refer to the caller's stack.
        auto out = std::make_shared<std::vector<u8>>();
        const auto wait_fence = RequestSyncOperation([this, out] {
            *out = renderer->GetAppletCaptureBuffer();
        });
        gpu_thread.TickGPU(is_async);
        WaitForSyncOperation(wait_fence);
        // Only access the vector after the callback's release fence. A
        // cancelled wait must not race a still-running capture operation.
        if (CurrentSyncRequestFence() < wait_fence) {
            return {};
        }
        return std::move(*out);
    }


    Core::System& system;

    std::unique_ptr<VideoCore::RendererBase> renderer;
    const bool use_nvdec;

    s32 new_channel_id{1};
    /// Shader build notifier
    VideoCore::ShaderNotify shader_notify;
    /// When true, we are about to shut down emulation session, so terminate outstanding tasks
    std::atomic_bool shutting_down{};

    std::array<std::atomic<u32>, Service::Nvidia::MaxSyncPoints> syncpoints{};

    std::array<std::list<u32>, Service::Nvidia::MaxSyncPoints> syncpt_interrupts;

    std::mutex sync_mutex;
    std::mutex device_mutex;

    std::condition_variable sync_cv;

    std::list<std::function<void()>> sync_requests;
    std::atomic<u64> current_sync_fence{};
    std::atomic<u64> last_sync_fence{};
    std::mutex sync_request_mutex;
    std::condition_variable sync_request_cv;

    const bool is_async;

    std::unique_ptr<Core::Frontend::GraphicsContext> cpu_context;

    Tegra::Control::Scheduler scheduler;
    std::mutex channel_mutex;
    ::Common::unordered_map<s32, std::shared_ptr<Tegra::Control::ChannelState>> channels;
    Tegra::Control::ChannelState* current_channel{};
    s32 bound_channel{-1};

    std::deque<size_t> free_swap_counters;
    std::deque<size_t> request_swap_counters;
    std::mutex request_swap_mutex;
    std::mutex composite_action_mutex;
    std::list<GuestCompositeAction> composite_actions;
    VideoCommon::DueComposites due_composites;
    bool sync_requests_stopped{}; // Protected by sync_request_mutex.
    u64 pending_composite_fence{};
    std::shared_ptr<std::atomic_bool> pending_composite_completion;
    VideoCommon::GPUThread::ThreadManager gpu_thread;
};

GPU::GPU(Core::System& system, bool is_async, bool use_nvdec)
    : impl{std::make_unique<Impl>(system, is_async, use_nvdec)}
{}

GPU::~GPU() { impl->NotifyShutdown(); }

std::shared_ptr<Control::ChannelState> GPU::AllocateChannel() {
    return impl->AllocateChannel();
}

void GPU::InitChannel(Control::ChannelState& to_init, u64 program_id) {
    impl->InitChannel(to_init, program_id);
}

void GPU::BindChannel(s32 channel_id) {
    impl->BindChannel(channel_id);
}

void GPU::ReleaseChannel(Control::ChannelState& to_release) {
    impl->ReleaseChannel(to_release);
}

void GPU::InitAddressSpace(Tegra::MemoryManager& memory_manager) {
    impl->InitAddressSpace(memory_manager);
}

void GPU::BindRenderer(std::unique_ptr<VideoCore::RendererBase> renderer) {
    impl->BindRenderer(std::move(renderer));
}

void GPU::FlushCommands() {
    impl->FlushCommands();
}

void GPU::InvalidateGPUCache() {
    impl->InvalidateGPUCache();
}

void GPU::ForEachPendingCpuWrite(const std::function<void(DAddr, size_t)>& callback) {
    impl->ForEachPendingCpuWrite(callback);
}

void GPU::OnCommandListEnd() {
    impl->OnCommandListEnd();
}

u64 GPU::RequestFlush(DAddr addr, std::size_t size) {
    return impl->RequestSyncOperation([this, addr, size]() {
        impl->renderer->ReadRasterizer()->FlushRegion(addr, size);
    });
}

u64 GPU::CurrentSyncRequestFence() const {
    return impl->CurrentSyncRequestFence();
}

void GPU::WaitForSyncOperation(u64 fence) {
    return impl->WaitForSyncOperation(fence);
}

void GPU::TickWork() {
    impl->TickWork();
}

/// Gets a mutable reference to the Host1x interface
Host1x::Host1x& GPU::Host1x() {
    return impl->system.Host1x();
}

/// Gets an immutable reference to the Host1x interface.
const Host1x::Host1x& GPU::Host1x() const {
    return impl->system.Host1x();
}

Engines::Maxwell3D& GPU::Maxwell3D() {
    return impl->current_channel->payload->maxwell_3d;
}

const Engines::Maxwell3D& GPU::Maxwell3D() const {
    return impl->current_channel->payload->maxwell_3d;
}

Engines::KeplerCompute& GPU::KeplerCompute() {
    return impl->current_channel->payload->kepler_compute;
}

const Engines::KeplerCompute& GPU::KeplerCompute() const {
    return impl->current_channel->payload->kepler_compute;
}

Tegra::DmaPusher& GPU::DmaPusher() {
    return impl->current_channel->payload->dma_pusher;
}

const Tegra::DmaPusher& GPU::DmaPusher() const {
    return impl->current_channel->payload->dma_pusher;
}

VideoCore::RendererBase& GPU::Renderer() {
    return *impl->renderer;
}

const VideoCore::RendererBase& GPU::Renderer() const {
    return *impl->renderer;
}

VideoCore::ShaderNotify& GPU::ShaderNotify() {
    return impl->shader_notify;
}

const VideoCore::ShaderNotify& GPU::ShaderNotify() const {
    return impl->shader_notify;
}

void GPU::RequestComposite(std::vector<Tegra::FramebufferConfig>&& layers,
                           std::vector<Service::Nvidia::NvFence>&& fences) {
    impl->RequestComposite(std::move(layers), std::move(fences));
}

bool GPU::TryWaitForComposite() {
    return impl->TryWaitForComposite();
}

void GPU::WaitForComposite() {
    impl->WaitForComposite();
}

std::vector<u8> GPU::GetAppletCaptureBuffer() {
    return impl->GetAppletCaptureBuffer();
}

u64 GPU::GetTicks() const {
    return impl->GetTicks();
}

bool GPU::IsAsync() const {
    return impl->is_async;
}

bool GPU::HasCpuBlockedNativeChannels() const {
    return impl->scheduler.HasCpuBlockedNativeChannels();
}

bool GPU::UseNvdec() const {
    return impl->use_nvdec;
}

void GPU::RendererFrameEndNotify() {
    impl->RendererFrameEndNotify();
}

void GPU::Start() {
    impl->Start();
}

void GPU::NotifyShutdown() {
    impl->NotifyShutdown();
}

void GPU::WaitForIdle() {
    impl->WaitForIdle();
}

#ifdef PS5_NATIVE
bool GPU::TryRetireNativeMappings() {
    return impl->TryRetireNativeMappings();
}
#endif

void GPU::ObtainContext() {
    impl->ObtainContext();
}

void GPU::ReleaseContext() {
    impl->ReleaseContext();
}

void GPU::PushGPUEntries(s32 channel, Tegra::CommandList&& entries) {
    static std::atomic<unsigned> submissions{};
    const auto count = ++submissions;
    if (count <= 3) LOG_INFO(Render_OpenGL, "EDEN_GUEST_GPU_SUBMIT count={} channel={}", count, channel);
    impl->PushGPUEntries(channel, std::move(entries));
}

VideoCore::RasterizerDownloadArea GPU::OnCPURead(PAddr addr, u64 size) {
    return impl->OnCPURead(addr, size);
}

void GPU::FlushRegion(DAddr addr, u64 size) {
    impl->FlushRegion(addr, size);
}

void GPU::InvalidateRegion(DAddr addr, u64 size) {
    impl->InvalidateRegion(addr, size);
}

bool GPU::OnCPUWrite(DAddr addr, u64 size) {
    return impl->OnCPUWrite(addr, size);
}

void GPU::FlushAndInvalidateRegion(DAddr addr, u64 size) {
    impl->FlushAndInvalidateRegion(addr, size);
}

} // namespace Tegra
