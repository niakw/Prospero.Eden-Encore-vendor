#include "performance.h"
#include "core/arm/debug.h"
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fmt/ranges.h>
#include <string_view>
#include <thread>
#include <set>
#include <mutex>
#include <string>
#include "common/assert.h"
#include "common/logging.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/hle/ipc.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/kernel/k_event.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/kernel/svc_results.h"
#include "core/hle/service/ipc_helpers.h"
#include "core/hle/service/kernel_helpers.h"
#include "core/hle/service/nx2_stub_interface.h"
#include "core/hle/service/service.h"
#include "core/hle/service/sm/sm.h"
#include "core/reporter.h"

namespace Service {

#ifdef PS5_NATIVE
namespace {
// Bounded, allocation-free outcome/hotness trace for shipping NS2 sessions.
// Enabled only while detailed GPU profiling is on; never changes IPC results.
struct Ns2HleOutcomeEntry {
    char name[24];
    unsigned command;
    unsigned long long calls;
    unsigned long long fails;
    unsigned last_result;
    unsigned last_words[4];
};
constexpr std::size_t Ns2HleOutcomeSlots = 128;
Ns2HleOutcomeEntry ns2_hle_outcomes[Ns2HleOutcomeSlots]{};
std::size_t ns2_hle_outcome_count{};
std::mutex ns2_hle_outcomes_mutex;

void RecordNs2HleOutcome(const char* service, unsigned command, unsigned result,
                         const u32* in_words) {
    if (!service) return;
    std::lock_guard lk{ns2_hle_outcomes_mutex};
    Ns2HleOutcomeEntry* entry = nullptr;
    for (std::size_t i = 0; i < ns2_hle_outcome_count; ++i) {
        if (ns2_hle_outcomes[i].command == command &&
            std::strncmp(ns2_hle_outcomes[i].name, service,
                         sizeof(ns2_hle_outcomes[i].name) - 1) == 0) {
            entry = &ns2_hle_outcomes[i];
            break;
        }
    }
    if (entry == nullptr) {
        if (ns2_hle_outcome_count >= Ns2HleOutcomeSlots) return;
        entry = &ns2_hle_outcomes[ns2_hle_outcome_count++];
        std::memset(entry, 0, sizeof(*entry));
        std::strncpy(entry->name, service, sizeof(entry->name) - 1);
        entry->command = command;
    }
    ++entry->calls;
    if (result != 0) {
        ++entry->fails;
        entry->last_result = result;
        for (unsigned i = 0; i < 4; ++i)
            entry->last_words[i] = in_words ? in_words[i] : 0;
        if (entry->fails <= 8 || (entry->fails & (entry->fails - 1)) == 0) {
            std::fprintf(stderr,
                         "EDEN_HLE_FAIL service=%s cmd=%u result=%08X fails=%llu calls=%llu "
                         "in=%08X,%08X,%08X,%08X\n",
                         entry->name, entry->command, entry->last_result, entry->fails,
                         entry->calls, entry->last_words[0], entry->last_words[1],
                         entry->last_words[2], entry->last_words[3]);
        }
    }
}
} // namespace

void ReportNs2HleTrace(const char* phase) {
    std::lock_guard lk{ns2_hle_outcomes_mutex};
    std::fprintf(stderr, "EDEN_HLE_TRACE phase=%s keys=%zu\n", phase, ns2_hle_outcome_count);
    unsigned long long total_calls = 0;
    for (std::size_t i = 0; i < ns2_hle_outcome_count; ++i)
        total_calls += ns2_hle_outcomes[i].calls;
    std::fprintf(stderr, "EDEN_HLE_TRACE_TOTAL phase=%s calls=%llu\n", phase, total_calls);
    unsigned long long shown_calls[12]{};
    for (unsigned rank = 0; rank < 12; ++rank) {
        std::size_t best = Ns2HleOutcomeSlots;
        for (std::size_t i = 0; i < ns2_hle_outcome_count; ++i) {
            if (ns2_hle_outcomes[i].calls == 0) continue;
            if (rank != 0 && ns2_hle_outcomes[i].calls >= shown_calls[rank - 1]) continue;
            if (best == Ns2HleOutcomeSlots ||
                ns2_hle_outcomes[i].calls > ns2_hle_outcomes[best].calls)
                best = i;
        }
        if (best == Ns2HleOutcomeSlots) break;
        const auto& row = ns2_hle_outcomes[best];
        shown_calls[rank] = row.calls;
        std::fprintf(stderr,
                     "EDEN_HLE_HOT phase=%s rank=%u service=%s cmd=%u calls=%llu fails=%llu "
                     "last=%08X in=%08X,%08X,%08X,%08X\n",
                     phase, rank, row.name, row.command, row.calls, row.fails,
                     row.last_result, row.last_words[0], row.last_words[1],
                     row.last_words[2], row.last_words[3]);
    }
}
#endif

[[nodiscard]] static bool IsSafeOptionalNoOp(std::string_view service_name,
                                             std::string_view function_name) {
    // not implemented yet on Encore: these commands only publish optional
    // notifications/telemetry. Eden does not require their side effects for
    // gameplay, so acknowledge them without inventing a larger subsystem.
    if (service_name == "pdm:ntfy") {
        return function_name == "NotifyAppletEvent" ||
               function_name == "NotifyOperationModeChangeEvent" ||
               function_name == "NotifyPowerStateChangeEvent" ||
               function_name == "NotifyClearAllEvent" ||
               function_name == "NotifyEventForDebug" ||
               function_name == "SuspendUserAccountEventService" ||
               function_name == "ResumeUserAccountEventService" ||
               function_name == "NotifyLibraryAppletEvent";
    }
    if (service_name == "ILogger") {
        return function_name == "TransmitHashedLog" || function_name == "DevNotify";
    }
    if (service_name == "erpt:c") {
        return function_name == "SetInitialLaunchSettingsCompletionTime" ||
               function_name == "ClearInitialLaunchSettingsCompletionTime" ||
               function_name == "UpdatePowerOnTime" ||
               function_name == "UpdateApplicationLaunchTime" ||
               function_name == "ClearApplicationLaunchTime" ||
               function_name == "RegisterRunningApplet" ||
               function_name == "UnregisterRunningApplet" ||
               function_name == "UpdateAppletSuspendedDuration" ||
               function_name == "InvalidateForcedShutdownDetection";
    }
    if (service_name == "eupld:c") {
        return function_name == "SetUrl" || function_name == "ImportCrt" ||
               function_name == "ImportPki" || function_name == "SetAutoUpload";
    }
    if (service_name == "ICommonStateGetter") {
        return function_name == "AllowToEnterSleep" ||
               function_name == "DisallowToEnterSleep";
    }
    if (service_name == "ISelfController") {
        return function_name == "SetDesirableKeyboardLayout" ||
               function_name == "ReportMultimediaError";
    }
    return false;
}

/// @brief Creates a function string for logging, complete with the name (or header code, depending
/// on what's passed in) the port name, and all the cmd_buf arguments.
[[maybe_unused]] static std::string MakeFunctionString(std::string_view name, std::string_view port_name, const u32* cmd_buf) {
    // Number of params == bits 0-5 + bits 6-11
    int num_params = (cmd_buf[0] & 0x3F) + ((cmd_buf[0] >> 6) & 0x3F);
    std::string function_string = fmt::format("fn '{}': port={}", name, port_name);
    for (int i = 1; i <= num_params; ++i)
        function_string += fmt::format(", cmd_buf[{}]={:#x}", i, cmd_buf[i]);
    return function_string;
}

ServiceFrameworkBase::ServiceFrameworkBase(Core::System& system_, const char* service_name_, u32 max_sessions_, InvokerFn* handler_invoker_)
    : SessionRequestHandler(system_.Kernel(), service_name_)
    , system{system_}
    , service_name{service_name_}
    , handler_invoker{handler_invoker_}
    , max_sessions{max_sessions_}
{}

ServiceFrameworkBase::~ServiceFrameworkBase() {
    // Wait for requests and retire the per-service placeholder event.
    const auto guard = ServiceFrameworkBase::LockService();
    if (stub_event) {
        stub_context->CloseEvent(stub_event);
    }
}

namespace {

constexpr u32 Nx2StubWords = 32;

bool IsNx2PlaceholderCaller(Service::HLERequestContext& ctx,
                            std::string_view service_name) {
    if (service_name.starts_with(Nx2StubPrefix)) {
        return true;
    }
    const auto* process = ctx.GetThread().GetOwnerProcess();
    // Use the generation carried by the effective NPDM-loaded process. Do not
    // infer platform generation from a game/program-id prefix.
    return process != nullptr && process->IsSwitch2();
}

void FillNx2StubWords(IPC::ResponseBuilder& rb) {
    for (u32 i = 0; i < Nx2StubWords; ++i) {
        rb.Push<u32>(0);
    }
}

void WarnNx2StubOnce(std::string_view owner, u32 command) {
    static std::mutex mutex;
    static std::set<std::pair<std::string, u32>> reported;
    std::scoped_lock guard{mutex};
    if (reported.emplace(std::string{owner}, command).second) {
        LOG_WARNING(Service, "(STUBBED) NX2 {}::{} placeholder reply", owner, command);
    }
}

} // namespace

bool ServiceFrameworkBase::StubAllowed(HLERequestContext& ctx) {
    if (Settings::values.use_auto_stub ||
        IsNx2PlaceholderCaller(ctx, service_name)) {
        WarnNx2StubOnce(service_name, ctx.GetCommand());
        return true;
    }
    const auto& table = ctx.IsTipc() ? handlers_tipc : handlers;
    const auto it = table.find(ctx.GetCommand());
    ReportUnimplementedFunction(ctx, it == table.end() ? nullptr : &it->second);
    return false;
}

void ServiceFrameworkBase::StubReplyZeroed(HLERequestContext& ctx) {
    if (!StubAllowed(ctx)) return;
    IPC::ResponseBuilder rb{ctx, 2 + Nx2StubWords};
    rb.Push(ResultSuccess);
    FillNx2StubWords(rb);
}

void ServiceFrameworkBase::StubReplyEvent(HLERequestContext& ctx) {
    if (!StubAllowed(ctx)) return;
    if (!stub_event) {
        stub_context = std::make_unique<KernelHelpers::ServiceContext>(system, service_name);
        stub_event = stub_context->CreateEvent(fmt::format("{}:StubEvent", service_name));
    }
    IPC::ResponseBuilder rb{ctx, 2 + Nx2StubWords, 1, 0};
    rb.Push(ResultSuccess);
    FillNx2StubWords(rb);
    rb.PushCopyObjects(ctx, stub_event->GetReadableEvent());
}

void ServiceFrameworkBase::StubReplyInterface(HLERequestContext& ctx) {
    if (!StubAllowed(ctx)) return;
    ReturnNx2StubInterface(system, ctx, service_name);
}


void ServiceFrameworkBase::RegisterHandlersBase(const FunctionInfoBase* functions, std::size_t n) {
    // Usually this array is sorted by id already, so hint to insert at the end
    handlers.reserve(handlers.size() + n);
    for (std::size_t i = 0; i < n; ++i)
        handlers.emplace_hint(handlers.cend(), functions[i].expected_header, functions[i]);
}

void ServiceFrameworkBase::RegisterHandlersBaseTipc(const FunctionInfoBase* functions, std::size_t n) {
    // Usually this array is sorted by id already, so hint to insert at the end
    handlers_tipc.reserve(handlers_tipc.size() + n);
    for (std::size_t i = 0; i < n; ++i)
        handlers_tipc.emplace_hint(handlers_tipc.cend(), functions[i].expected_header, functions[i]);
}

void ServiceFrameworkBase::ReportUnimplementedFunction(HLERequestContext& ctx,
                                                       const FunctionInfoBase* info) {
    auto cmd_buf = ctx.CommandBuffer();
    std::string function_name = info == nullptr ? "<unknown>" : info->name;

    fmt::memory_buffer buf;
    fmt::format_to(std::back_inserter(buf), "function '{}({})': port='{}' cmd_buf={{[0]={:#x}", ctx.GetCommand(), function_name, service_name, cmd_buf[0]);
    for (int i = 1; i <= 8; ++i)
        fmt::format_to(std::back_inserter(buf), ", [{}]={:#x}", i, cmd_buf[i]);
    buf.push_back('}');

    if (info != nullptr && IsSafeOptionalNoOp(service_name, function_name)) {
        // not implemented yet on Encore: optional service with no guest-visible
        // output contract needed by Eden. Deliberately succeed as a no-op.
        LOG_WARNING(Service, "(STUBBED) optional no-op {}::{} ({})", service_name,
                    ctx.GetCommand(), function_name);
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess);
        return;
    }

    if (Settings::values.use_auto_stub ||
        IsNx2PlaceholderCaller(ctx, service_name)) {
        // Lichii replies with 32 initialized output words even for unknown
        // NS2 commands. A short success header can leak stale request data
        // into the guest's output layout.
        WarnNx2StubOnce(service_name, ctx.GetCommand());
        IPC::ResponseBuilder rb{ctx, 2 + Nx2StubWords};
        rb.Push(ResultSuccess);
        FillNx2StubWords(rb);
        return;
    }

    system.GetReporter().SaveUnimplementedFunctionReport(ctx, ctx.GetCommand(), function_name, service_name);
    UNIMPLEMENTED_MSG("Unknown / unimplemented {}", fmt::to_string(buf));
    LOG_WARNING(Service, "Unsupported IPC command: {}::{} ({})", service_name,
                ctx.GetCommand(), function_name);
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(Kernel::ResultNotImplemented);
}

void ServiceFrameworkBase::InvokeRequest(HLERequestContext& ctx) {
    auto it = handlers.find(ctx.GetCommand());
    FunctionInfoBase const* info = it == handlers.end() ? nullptr : &it->second;
    if (info == nullptr || info->handler_callback == nullptr)
        return ReportUnimplementedFunction(ctx, info);

    LOG_TRACE(Service, "{}", MakeFunctionString(info->name, GetServiceName(), ctx.CommandBuffer()));
    handler_invoker(this, info->handler_callback, ctx);


}

void ServiceFrameworkBase::InvokeRequestTipc(HLERequestContext& ctx) {
    auto it = handlers_tipc.find(ctx.GetCommand());
    FunctionInfoBase const* info = it == handlers_tipc.end() ? nullptr : &it->second;
    if (info == nullptr || info->handler_callback == nullptr)
        return ReportUnimplementedFunction(ctx, info);

    LOG_TRACE(Service, "{}", MakeFunctionString(info->name, GetServiceName(), ctx.CommandBuffer()));
    handler_invoker(this, info->handler_callback, ctx);
}

Result ServiceFrameworkBase::HandleSyncRequest(Kernel::KServerSession& session,
                                               HLERequestContext& ctx) {
    const auto guard = LockService();

    Result result = ResultSuccess;

    switch (ctx.GetCommandType()) {
    case IPC::CommandType::Close:
    case IPC::CommandType::TIPC_Close: {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess);
        result = IPC::ResultSessionClosed;
        break;
    }
    case IPC::CommandType::ControlWithContext:
    case IPC::CommandType::Control: {
        system.ServiceManager().InvokeControlRequest(ctx);
        break;
    }
    case IPC::CommandType::RequestWithContext:
    case IPC::CommandType::Request: {
        {
#ifdef PS5_NATIVE
            const bool profile_hle = ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed);
            const auto hle_start = profile_hle ? ::Eden::Performance::NowNs() : 0;
            u32 ns2_in_words[4]{};
            if (profile_hle) {
                const u32* const cb = ctx.CommandBuffer();
                for (unsigned i = 0; i < 4; ++i) ns2_in_words[i] = cb[i];
            }
#endif
        InvokeRequest(ctx);
#ifdef PS5_NATIVE
            if (profile_hle) {
                const unsigned offset = ctx.GetDataPayloadOffset();
                const u32 reply = offset < IPC::COMMAND_BUFFER_LENGTH ? ctx.CommandBuffer()[offset] : 0;
                RecordNs2HleOutcome(service_name, ctx.GetCommand(), reply, ns2_in_words);
            }
            if (profile_hle)
                ::Eden::Performance::RecordHle(service_name, ctx.GetCommand(), ::Eden::Performance::NowNs() - hle_start);
#endif
            if (::Eden::Performance::trace_fs_callers.load(std::memory_order_relaxed) && std::string_view{service_name} == "IFileSystem") {
                std::string frames;
                for (const auto& entry : Core::GetBacktrace(&ctx.GetThread()))
                    frames += fmt::format(" {}+{:X}", entry.module, entry.offset);
                LOG_WARNING(Service_FS, "EDEN_FS_CALLER command={} thread={} name={} frames={}", ctx.GetCommand(),
                            ctx.GetThread().GetThreadId(), Core::GetThreadName(&ctx.GetThread()).value_or("-"), frames);
            }
        }
        break;
    }
    default:
        if (ctx.IsTipc()) {
        {
#ifdef PS5_NATIVE
            const bool profile_hle = ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed);
            const auto hle_start = profile_hle ? ::Eden::Performance::NowNs() : 0;
            u32 ns2_in_words[4]{};
            if (profile_hle) {
                const u32* const cb = ctx.CommandBuffer();
                for (unsigned i = 0; i < 4; ++i) ns2_in_words[i] = cb[i];
            }
#endif
            InvokeRequestTipc(ctx);
#ifdef PS5_NATIVE
            if (profile_hle) {
                const unsigned offset = ctx.GetDataPayloadOffset();
                const u32 reply = offset < IPC::COMMAND_BUFFER_LENGTH ? ctx.CommandBuffer()[offset] : 0;
                RecordNs2HleOutcome(service_name, ctx.GetCommand(), reply, ns2_in_words);
            }
            if (profile_hle)
                ::Eden::Performance::RecordHle(service_name, ctx.GetCommand(), ::Eden::Performance::NowNs() - hle_start);
#endif
            if (::Eden::Performance::trace_fs_callers.load(std::memory_order_relaxed) && std::string_view{service_name} == "IFileSystem") {
                std::string frames;
                for (const auto& entry : Core::GetBacktrace(&ctx.GetThread()))
                    frames += fmt::format(" {}+{:X}", entry.module, entry.offset);
                LOG_WARNING(Service_FS, "EDEN_FS_CALLER command={} thread={} name={} frames={}", ctx.GetCommand(),
                            ctx.GetThread().GetThreadId(), Core::GetThreadName(&ctx.GetThread()).value_or("-"), frames);
            }
        }
            break;
        }

        UNIMPLEMENTED_MSG("command_type={}", ctx.GetCommandType());
        break;
    }

    // If emulation was shutdown, we are closing service threads, do not write the response back to
    // memory that may be shutting down as well.
    if (system.IsPoweredOn() && !ctx.GetIsDeferred()) {
        const auto publication_result = ctx.WriteToOutgoingCommandBuffer();
#if defined(EDEN_HOST_GSV) && !defined(PS5_NATIVE)
        // The Linux corpus reaches delegated NVDRV but exits before a frame.
        // Observe only the graphics IPC reply result and transport status,
        // never request payloads, handles, addresses or guest memory.
        const std::string_view owner{service_name};
        const auto type = ctx.GetCommandType();
        if ((type == IPC::CommandType::Request ||
             type == IPC::CommandType::RequestWithContext ||
             (ctx.IsTipc() && type != IPC::CommandType::TIPC_Close)) &&
            (owner == "ISelfController" || owner == "IGraphicsSupervisor" ||
             owner == "IVi2Session" || owner == "nx2:nvsrv" ||
             owner == "nx2:syncpt" || owner == "IGpuSession" || owner == "IGpuWorker")) {
            static std::atomic<unsigned> replies{0};
            const auto sequence = replies.fetch_add(1, std::memory_order_relaxed) + 1;
            const auto offset = ctx.GetDataPayloadOffset();
            if (sequence <= 256 && offset > 0 && offset < IPC::COMMAND_BUFFER_LENGTH) {
                LOG_INFO(Service, "EDEN_HOST_NS2_IPC_REPLY owner={} cmd={} result={:#x} transport={:#x}",
                         owner, ctx.GetCommand(), ctx.CommandBuffer()[offset],
                         publication_result.raw);
            }
        }
#endif
        if (R_FAILED(publication_result)) {
            return publication_result;
        }
    }

    return result;
}

} // namespace Service
