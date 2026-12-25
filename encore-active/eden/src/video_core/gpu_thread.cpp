#ifdef PS5_NATIVE
namespace VideoCore { class RendererBase; }
namespace Eden { bool LoadingTick(VideoCore::RendererBase&, bool idle); }
#endif
#include "gpu_failure.h"
#include "crash_report.h"
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/assert.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include "common/thread.h"
#include "core/core.h"
#include "core/frontend/graphics_context.h"
#include "video_core/control/scheduler.h"
#include "video_core/dma_pusher.h"
#include "video_core/gpu.h"
#include "video_core/gpu_thread.h"
#include "video_core/host1x/host1x.h"
#include "video_core/renderer_base.h"
#ifdef PS5_NATIVE
#include <array>
#include <chrono>
#include "core/hle/kernel/k_light_lock.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_scheduler.h"
#include "core/hle/kernel/k_thread.h"
#endif

namespace VideoCommon::GPUThread {

ThreadManager::ThreadManager(Core::System& system_)
    : system{system_}
{}

ThreadManager::~ThreadManager() { Stop(); }

#ifdef PS5_NATIVE
namespace {
struct GuestWaitSnapshot {
    u64 id{};
    u64 pc{}, lr{}, sp{};
    unsigned state{}, reason{};
};

// Bounded, read-only guest thread snapshot for a GPU worker that has had no
// work for 12 seconds. Copy under the process/scheduler locks, log outside
// them. Symbolize PCs offline with the build's ELF, as with crash reports.
void DumpGuestThreads(Core::System& system, unsigned completed,
                      unsigned dispatches, bool pending_native) {
    auto* process = system.ApplicationProcess();
    if (!process) return;
    std::array<GuestWaitSnapshot, 64> snapshot{};
    std::size_t total = 0;
    std::size_t count = 0;
    {
        Kernel::KScopedLightLock list_lock{process->GetListLock()};
        Kernel::KScopedSchedulerLock scheduler_lock{system.Kernel()};
        using Reason = Kernel::ThreadWaitReasonForDebugging;
        for (const auto& thread : process->GetThreadList()) {
            ++total;
            if (count == snapshot.size()) continue;
            const auto reason = thread.GetState() == Kernel::ThreadState::Waiting
                ? thread.GetWaitReasonForDebugging() : Reason::None;
            const auto& thread_context = thread.GetContext();
            snapshot[count++] = {
                thread.GetThreadId(), thread_context.pc, thread_context.lr,
                thread_context.sp, static_cast<unsigned>(thread.GetRawState()),
                static_cast<unsigned>(reason)};
        }
    }
    std::fprintf(stderr,
        "EDEN_GPU_IDLE_DUMP completed=%u dispatches=%u pending_native=%u "
        "total=%zu captured=%zu reason_enum=0:none,1:sleep,2:ipc,3:sync,4:condvar,5:arbitration,6:suspended\n",
        completed, dispatches, pending_native ? 1U : 0U, total, count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto& t = snapshot[i];
        std::fprintf(stderr,
            "EDEN_GPU_IDLE_THREAD tid=%llu state=%#x reason=%u pc=%#llx lr=%#llx sp=%#llx\n",
            static_cast<unsigned long long>(t.id), t.state, t.reason,
            static_cast<unsigned long long>(t.pc),
            static_cast<unsigned long long>(t.lr),
            static_cast<unsigned long long>(t.sp));
    }
}
} // namespace
#endif

void ThreadManager::RunWorker(VideoCore::RendererBase& renderer, Core::Frontend::GraphicsContext& context, Tegra::Control::Scheduler& scheduler) {
    const auto stop_token = stop_source.get_token();
    t_is_worker_thread = true;
    SCOPE_EXIT { t_is_worker_thread = false; };
        Common::SetCurrentThreadName("GPU");
        Common::SetCurrentThreadPriority(Common::ThreadPriority::Critical);
        Common::SetCurrentThreadToPerformanceCores();
        system.RegisterHostThread();

        auto current_context = context.Acquire();
        unsigned completed_gpu_commands = 0;
        unsigned dispatches = 0;
#ifdef PS5_NATIVE
        auto last_activity = std::chrono::steady_clock::now();
        unsigned idle_dumps = 0;
        const auto note_activity = [&] {
            last_activity = std::chrono::steady_clock::now();
            idle_dumps = 0;
        };
        const auto maybe_dump_idle = [&](bool pending_native) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last_activity >= std::chrono::seconds{12} && idle_dumps < 4) {
                DumpGuestThreads(system, completed_gpu_commands, dispatches,
                                 pending_native);
                ++idle_dumps;
                last_activity = now;
            }
        };
#endif
        CommandDataContainer next;
        while (!stop_token.stop_requested()) {
            if (scheduler.HasPendingNativeChannels()) {
                // CPU writes may satisfy a semaphore even without a new GPU
                // submission; retry without blocking the command queue.
                scheduler.ResumePendingNative(system.GPU());
                if (!state.queue.TryPop(next)) {
                    renderer.ReadRasterizer()->CommitSyncOperations();
#ifdef PS5_NATIVE
                    maybe_dump_idle(true);
                    Eden::LoadingTick(renderer, true);
#endif
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
#ifdef PS5_NATIVE
            } else if (Eden::LoadingTick(renderer, false)) {
                if (!state.queue.TryPop(next)) {
                    renderer.ReadRasterizer()->CommitSyncOperations();
                    Eden::LoadingTick(renderer, true);
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
#endif
            } else {
                if (!state.queue.TryPop(next)) {
                    // No later command can retire unfenced SyncOperation
                    // releases while the whole GPU queue is asleep.
                    renderer.ReadRasterizer()->CommitSyncOperations();
#ifdef PS5_NATIVE
                    maybe_dump_idle(false);
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    continue;
#else
                    state.queue.PopWait(next, stop_token);
#endif
                }
            }
            if (stop_token.stop_requested()) {
                break;
            }
#ifdef PS5_NATIVE
            note_activity();
#endif
            if (auto* submit_list = std::get_if<SubmitListCommand>(&next.data)) {
                const auto count = ++dispatches;
                ::Eden::PublishGpuSubmissionSample(count);
                if (count <= 3) LOG_INFO(Render_OpenGL, "EDEN_GPU_DISPATCH_BEGIN count={}", count);
                scheduler.Push(system.GPU(), submit_list->channel, std::move(submit_list->entries));
                if (count <= 3) LOG_INFO(Render_OpenGL, "EDEN_GPU_DISPATCH_END count={}", count);
            } else if (std::holds_alternative<GPUTickCommand>(next.data)) {
                system.GPU().TickWork();
            } else if (auto* retire = std::get_if<RetireChannelCommand>(&next.data)) {
                // Unlike TickWork from a draw, this is outside all dispatch leases.
                retire->action();
            } else if (const auto* flush = std::get_if<FlushRegionCommand>(&next.data)) {
                renderer.ReadRasterizer()->FlushRegion(flush->addr, flush->size);
            } else if (const auto* invalidate = std::get_if<InvalidateRegionCommand>(&next.data)) {
                renderer.ReadRasterizer()->OnCacheInvalidation(invalidate->addr, invalidate->size);
            } else {
                ASSERT(false);
            }
            // Release publishes completed GPU work to acquire-side fence readers.
            state.signaled_fence.store(next.fence, std::memory_order_release);
            if ((++completed_gpu_commands & 63u) == 0u)
                ::Eden::Crash::gpu_completed_commands.fetch_add(64, std::memory_order_relaxed);
            if (next.block) {
                // The producer may hold write_lock while the FIFO is full.
                // Never acquire it here: only this separate completion mutex
                // participates in the wait/notify handshake.
                std::scoped_lock lk{state.completion_lock};
                state.cv.notify_all();
            }
        }
}

void ThreadManager::SubmitList(s32 channel, Tegra::CommandList&& entries, bool is_async) {
    PushCommand(SubmitListCommand(channel, std::move(entries)), false, is_async);
}

void ThreadManager::FlushRegion(DAddr addr, u64 size, bool is_async) {
    if (!is_async) {
        // Always flush with synchronous GPU mode
        PushCommand(FlushRegionCommand(addr, size), false, is_async);
    }
}

void ThreadManager::TickGPU(bool is_async) {
    PushCommand(GPUTickCommand(), false, is_async);
}

void ThreadManager::RetireChannelAtBoundary(std::function<void()> action, bool is_async) {
    // A successful return from the blocking command publishes retirement
    // through the existing release/acquire worker fence, not a draw tick.
    PushCommand(RetireChannelCommand{std::move(action)}, true, is_async);
}

void ThreadManager::InvalidateRegion(DAddr addr, u64 size) {
    rasterizer->OnCacheInvalidation(addr, size);
}

void ThreadManager::FlushAndInvalidateRegion(DAddr addr, u64 size, bool is_async) {
    if (Settings::IsGPULevelHigh()) {
        if (!is_async) {
            PushCommand(FlushRegionCommand(addr, size), false, is_async);
        } else {
            auto& gpu = system.GPU();
            const u64 fence = gpu.RequestFlush(addr, size);
            TickGPU(is_async);
            gpu.WaitForSyncOperation(fence);
        }
    }
    rasterizer->OnCacheInvalidation(addr, size);
}

u64 ThreadManager::PushCommand(CommandData&& command_data, bool block, bool is_async) {
    if (!is_async) {
        // In synchronous GPU mode, block the caller until the command has executed
        block = true;
    }

    std::unique_lock lk(state.write_lock);
    const u64 fence{++state.last_fence};
    bool pushed = false;
    if (!stop_source.stop_requested()) {
        pushed = state.queue.TryEmplace(std::move(command_data), fence, block);
        if (!pushed) {
        pushed = state.queue.EmplaceWaitWithStopToken(stop_source.get_token(),
            std::move(command_data), fence, block);
        }
    }
    if (!pushed) {
        if (stop_source.stop_requested()) {
            if (const auto failure = Eden::PeekGpuFailure()) {
                std::rethrow_exception(failure);
            }
        }
        return state.signaled_fence.load(std::memory_order_acquire);
    }

    if (block) {
        const auto completion_token = stop_source.get_token();
        lk.unlock();
        std::unique_lock completion_lk{state.completion_lock};
        const bool completed = state.cv.wait(completion_lk, completion_token, [this, fence] {
            return fence <= state.signaled_fence.load(std::memory_order_acquire);
        });
        if (!completed) {
            if (const auto failure = Eden::PeekGpuFailure()) {
                std::rethrow_exception(failure);
            }
            return state.signaled_fence.load(std::memory_order_acquire);
        }
    }

    return fence;
}

} // namespace VideoCommon::GPUThread

// SPDX-License-Identifier: GPL-3.0-or-later
// PS5-only ThreadManager lifecycle; RunWorker retains Eden's worker body.
#include <memory>
#include <cstdio>
#include <system_error>
#include "diagnostics.h"
#include "gpu_failure.h"

namespace VideoCommon::GPUThread {
void ThreadManager::StartThread(VideoCore::RendererBase& renderer,
        Core::Frontend::GraphicsContext& context, Tegra::Control::Scheduler& scheduler) {
    Stop();
    (void)Eden::TakeGpuFailure();
    stop_source = std::stop_source{};
    rasterizer = renderer.ReadRasterizer();
    const auto check = [](int result) {
        if (result) throw std::system_error(result, std::generic_category(), "PS5 GPU worker");
    };
    pthread_attr_t attributes;
    check(pthread_attr_init(&attributes));
    struct DestroyAttributes {
        pthread_attr_t* attributes;
        ~DestroyAttributes() {
            if (pthread_attr_destroy(attributes)) std::terminate();
        }
    } cleanup{&attributes};
    check(pthread_attr_setstacksize(&attributes, 1024 * 1024));
    struct StartData {
        ThreadManager* owner;
        VideoCore::RendererBase& renderer;
        Core::Frontend::GraphicsContext& context;
        Tegra::Control::Scheduler& scheduler;
    };
    auto data = std::make_unique<StartData>(StartData{this, renderer, context, scheduler});
    check(pthread_create(&thread, &attributes, [](void* opaque) noexcept -> void* {
        const std::unique_ptr<StartData> start{static_cast<StartData*>(opaque)};
        try {
            start->owner->RunWorker(start->renderer, start->context, start->scheduler);
        } catch (const std::exception& error) {
            Eden::Report("GPU worker", error.what());
            Eden::RecordGpuFailure(std::current_exception());
            start->owner->stop_source.request_stop();
        } catch (...) {
            Eden::Report("GPU worker", "Unknown exception");
            Eden::RecordGpuFailure(std::current_exception());
            start->owner->stop_source.request_stop();
        }
        return nullptr;
    }, data.get()));
    data.release();
    thread_joinable = true;
    std::puts("EDEN_GPU_WORKER_STACK bytes=1048576");
}

void ThreadManager::Stop() {
    stop_source.request_stop();
    if (thread_joinable) {
        if (pthread_join(thread, nullptr)) std::terminate();
        thread_joinable = false;
    }
    // The worker has exited: it is now safe to discard old queued commands.
    // Otherwise a later StartThread can execute stale work in a new GPU context.
    // The producer lock prevents a concurrent PushCommand from racing the drain.
    std::scoped_lock lock{state.write_lock};
    CommandDataContainer abandoned;
    while (state.queue.TryPop(abandoned)) {
    }
}
} // namespace VideoCommon::GPUThread
