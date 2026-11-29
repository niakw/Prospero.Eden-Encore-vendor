// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2024 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/hle/service/sm/sm.h"
#include "core/hle/api_version.h"
#include "core/hle/result.h"
#include "core/hle/service/am/applet.h"
#include "core/hle/service/am/applet_manager.h"
#include "core/hle/service/am/process_creation.h"
#include "core/hle/service/am/service/home_menu_functions.h"
#include "core/hle/service/am/service/lock_accessor.h"
#include "core/hle/service/am/window_system.h"
#include "core/hle/service/cmif_serialization.h"
#include "core/hle/service/am/am_results.h"
#include "core/hle/service/am/service/storage.h"
#include "core/hle/service/ns/application_manager_interface.h"
#include "core/hle/service/ns/service_getter_interface.h"

namespace Service::AM {

IHomeMenuFunctions::IHomeMenuFunctions(Core::System& system_, std::shared_ptr<Applet> applet,
                                       WindowSystem& window_system)
    : ServiceFramework{system_, "IHomeMenuFunctions"}, m_window_system{window_system},
      m_applet{std::move(applet)}, m_context{system, "IHomeMenuFunctions"} {
    // clang-format off
    static const FunctionInfo functions[] = {
        {10, D<&IHomeMenuFunctions::RequestToGetForeground>, "RequestToGetForeground"},
        {11, D<&IHomeMenuFunctions::LockForeground>, "LockForeground"},
        {12, D<&IHomeMenuFunctions::UnlockForeground>, "UnlockForeground"},
        {20, D<&IHomeMenuFunctions::PopFromGeneralChannel>, "PopFromGeneralChannel"},
        {21, D<&IHomeMenuFunctions::GetPopFromGeneralChannelEvent>, "GetPopFromGeneralChannelEvent"},
        {30, D<&IHomeMenuFunctions::GetHomeButtonWriterLockAccessor>, "GetHomeButtonWriterLockAccessor"},
        {31, D<&IHomeMenuFunctions::GetWriterLockAccessorEx>, "GetWriterLockAccessorEx"},
        {40, D<&IHomeMenuFunctions::IsSleepEnabled>, "IsSleepEnabled"},
        {41, D<&IHomeMenuFunctions::IsRebootEnabled>, "IsRebootEnabled"},
        {50, D<&IHomeMenuFunctions::LaunchSystemApplet>, "LaunchSystemApplet"},
        {51, D<&IHomeMenuFunctions::LaunchStarter>, "LaunchStarter"},
        {100, D<&IHomeMenuFunctions::RejectDebugOnlyCommand>, "PopRequestLaunchApplicationForDebug"},
        {110, D<&IHomeMenuFunctions::IsForceTerminateApplicationDisabledForDebug>, "IsForceTerminateApplicationDisabledForDebug"},
        {200, D<&IHomeMenuFunctions::RejectDebugOnlyCommand>, "LaunchDevMenu"},
        {1000, D<&IHomeMenuFunctions::SetLastApplicationExitReason>, "SetLastApplicationExitReason"},
    };
    // clang-format on

    RegisterHandlers(functions);
}

IHomeMenuFunctions::~IHomeMenuFunctions() = default;

Result IHomeMenuFunctions::RejectDebugOnlyCommand() {
    LOG_WARNING(Service_AM, "Rejected Home Menu debug command on release runtime");
    R_RETURN(ResultUnknown);
}

Result IHomeMenuFunctions::RequestToGetForeground() {
    LOG_INFO(Service_AM, "called");
    m_window_system.RequestHomeMenuToGetForeground();
    R_SUCCEED();
}

Result IHomeMenuFunctions::LockForeground() {
    LOG_INFO(Service_AM, "called");
    m_window_system.RequestLockHomeMenuIntoForeground();
    R_SUCCEED();
}

Result IHomeMenuFunctions::UnlockForeground() {
    LOG_INFO(Service_AM, "called");
    m_window_system.RequestUnlockHomeMenuIntoForeground();
    R_SUCCEED();
}

Result IHomeMenuFunctions::PopFromGeneralChannel(Out<SharedPointer<IStorage>> out_storage) {
    LOG_DEBUG(Service_AM, "called");

    std::vector<u8> data;
    if (!system.TryPopGeneralChannel(data)) {
        R_THROW(AM::ResultNoDataInChannel);
    }

    *out_storage = std::make_shared<IStorage>(system, std::move(data));
    R_SUCCEED();
}

Result IHomeMenuFunctions::GetPopFromGeneralChannelEvent(
    OutCopyHandle<Kernel::KReadableEvent> out_event) {
    LOG_INFO(Service_AM, "called");
    *out_event = system.GetGeneralChannelEvent().GetHandle();
    R_SUCCEED();
}

Result IHomeMenuFunctions::GetHomeButtonWriterLockAccessor(
    Out<SharedPointer<ILockAccessor>> out_lock_accessor) {
    LOG_INFO(Service_AM, "called");
    *out_lock_accessor = std::make_shared<ILockAccessor>(system);
    R_SUCCEED();
}

Result IHomeMenuFunctions::GetWriterLockAccessorEx(
    Out<SharedPointer<ILockAccessor>> out_lock_accessor, u32 button_type) {
    LOG_INFO(Service_AM, "called, button_type={}", button_type);
    R_UNLESS(button_type <= 3, ResultUnknown);
    *out_lock_accessor = std::make_shared<ILockAccessor>(system);
    R_SUCCEED();
}

Result IHomeMenuFunctions::LaunchSystemApplet() {
    auto ns_am2 = system.ServiceManager().GetService<NS::IServiceGetterInterface>("ns:am2", true);
    R_UNLESS(ns_am2 != nullptr, ResultUnknown);

    std::shared_ptr<NS::IApplicationManagerInterface> app_man;
    R_TRY(ns_am2->GetApplicationManagerInterface(&app_man));

    u64 process_id{};
    R_TRY(app_man->LaunchSystemApplet(&process_id));
    LOG_INFO(Service_AM, "launched system applet, process_id={}", process_id);
    R_SUCCEED();
}

Result IHomeMenuFunctions::LaunchStarter() {
    constexpr u64 StarterProgramId = static_cast<u64>(AppletProgramId::Starter);
    LOG_INFO(Service_AM, "called, program_id={:016X}", StarterProgramId);

    auto process =
        CreateProcess(system, StarterProgramId, 1, HLE::ApiVersion::HOS_VERSION_MAJOR);
    R_UNLESS(process != nullptr, ResultUnknown);

    const auto starter = std::make_shared<Applet>(system, std::move(process), true);
    starter->program_id = StarterProgramId;
    starter->applet_id = AppletId::Starter;
    starter->type = AppletType::LibraryApplet;
    starter->library_applet_mode = LibraryAppletMode::AllForeground;

    m_window_system.TrackApplet(starter, true);
    starter->process->Run();
    R_SUCCEED();
}

Result IHomeMenuFunctions::IsSleepEnabled(Out<bool> out_is_sleep_enbaled) {
    LOG_INFO(Service_AM, "called");
    *out_is_sleep_enbaled = false;
    R_SUCCEED();
}

Result IHomeMenuFunctions::IsRebootEnabled(Out<bool> out_is_reboot_enbaled) {
    LOG_INFO(Service_AM, "called");
    *out_is_reboot_enbaled = true;
    R_SUCCEED();
}

Result IHomeMenuFunctions::SetLastApplicationExitReason(s32 reason) {
    std::scoped_lock lk{m_applet->lock};
    m_applet->last_application_exit_reason = reason;
    LOG_DEBUG(Service_AM, "called, reason={}", reason);
    R_SUCCEED();
}

Result IHomeMenuFunctions::IsForceTerminateApplicationDisabledForDebug(
    Out<bool> out_is_force_terminate_application_disabled_for_debug) {
    LOG_INFO(Service_AM, "called");
    *out_is_force_terminate_application_disabled_for_debug = false;
    R_SUCCEED();
}

} // namespace Service::AM
