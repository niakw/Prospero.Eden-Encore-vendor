// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2024 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstring>

#include "core/hle/service/am/am_results.h"
#include "common/settings.h"
#include "core/core.h"
#include "core/file_sys/common_funcs.h"
#include "core/hle/service/am/applet.h"
#include "core/hle/service/am/service/applet_common_functions.h"
#include "core/hle/service/am/service/storage.h"
#include "core/hle/service/cmif_serialization.h"
#include "core/hle/service/vi/vi_types.h"

namespace Service::AM {

IAppletCommonFunctions::IAppletCommonFunctions(Core::System& system_,
                                               std::shared_ptr<Applet> applet_)
    : ServiceFramework{system_, "IAppletCommonFunctions"}, applet{std::move(applet_)} {
    // clang-format off
    static const FunctionInfo functions[] = {
        {0, D<&IAppletCommonFunctions::SetTerminateResult>, "SetTerminateResult"},
        {10, D<&IAppletCommonFunctions::ReadThemeStorage>, "ReadThemeStorage"},
        {11, D<&IAppletCommonFunctions::WriteThemeStorage>, "WriteThemeStorage"},
        {20, D<&IAppletCommonFunctions::PushToAppletBoundChannel>, "PushToAppletBoundChannel"},
        {21, D<&IAppletCommonFunctions::TryPopFromAppletBoundChannel>, "TryPopFromAppletBoundChannel"},
        {40, D<&IAppletCommonFunctions::GetDisplayLogicalResolution>, "GetDisplayLogicalResolution"},
        {42, D<&IAppletCommonFunctions::SetDisplayMagnification>, "SetDisplayMagnification"},
        {50, D<&IAppletCommonFunctions::SetHomeButtonDoubleClickEnabled>, "SetHomeButtonDoubleClickEnabled"},
        {51, D<&IAppletCommonFunctions::GetHomeButtonDoubleClickEnabled>, "GetHomeButtonDoubleClickEnabled"},
        {52, D<&IAppletCommonFunctions::IsHomeButtonShortPressedBlocked>, "IsHomeButtonShortPressedBlocked"},
        {60, D<&IAppletCommonFunctions::IsVrModeCurtainRequired>, "IsVrModeCurtainRequired"},
        {61, D<&IAppletCommonFunctions::IsSleepRequiredByHighTemperature>, "IsSleepRequiredByHighTemperature"},
        {62, D<&IAppletCommonFunctions::IsSleepRequiredByLowBattery>, "IsSleepRequiredByLowBattery"},
        {70, D<&IAppletCommonFunctions::SetCpuBoostRequestPriority>, "SetCpuBoostRequestPriority"},
        {80, D<&IAppletCommonFunctions::SetHandlingCaptureButtonShortPressedMessageEnabledForApplet>, "SetHandlingCaptureButtonShortPressedMessageEnabledForApplet"},
        {81, D<&IAppletCommonFunctions::SetHandlingCaptureButtonLongPressedMessageEnabledForApplet>, "SetHandlingCaptureButtonLongPressedMessageEnabledForApplet"},
        {90, D<&IAppletCommonFunctions::RejectUnavailableNamedChannelAsParent>, "OpenNamedChannelAsParent"},
        {91, D<&IAppletCommonFunctions::RejectUnavailableNamedChannelAsChild>, "OpenNamedChannelAsChild"},
        {100, D<&IAppletCommonFunctions::SetApplicationCoreUsageMode>, "SetApplicationCoreUsageMode"},
        {300, D<&IAppletCommonFunctions::GetCurrentApplicationId>, "GetCurrentApplicationId"},
        {310, D<&IAppletCommonFunctions::IsSystemAppletHomeMenu>, "IsSystemAppletHomeMenu"}, //19.0.0+
        {320, D<&IAppletCommonFunctions::SetGpuTimeSliceBoost>, "SetGpuTimeSliceBoost"}, //19.0.0+
        {321, D<&IAppletCommonFunctions::SetGpuTimeSliceBoostDueToApplication>, "SetGpuTimeSliceBoostDueToApplication"}, //19.0.0+
        {350, D<&IAppletCommonFunctions::Unknown350>, "Unknown350"} //20.0.0+
    };
    // clang-format on

    RegisterHandlers(functions);
}

IAppletCommonFunctions::~IAppletCommonFunctions() = default;

Result IAppletCommonFunctions::SetTerminateResult(Result terminate_result) {
    LOG_DEBUG(Service_AM, "called, result={:#x}", terminate_result.GetInnerValue());
    std::scoped_lock lk{applet->lock};
    applet->terminate_result = terminate_result;
    R_SUCCEED();
}

Result IAppletCommonFunctions::ReadThemeStorage(
    Out<u64> out_transfer_size, u64 offset,
    OutBuffer<BufferAttr_HipcAutoSelect> out_buffer) {
    LOG_DEBUG(Service_AM, "called, offset={} size={}", offset, out_buffer.size());

    std::scoped_lock lk{applet->lock};
    if (offset >= applet->theme_storage.size()) {
        *out_transfer_size = 0;
        R_SUCCEED();
    }

    const auto start = static_cast<std::size_t>(offset);
    const auto transfer_size =
        (std::min)(out_buffer.size(), applet->theme_storage.size() - start);
    std::memcpy(out_buffer.data(), applet->theme_storage.data() + start, transfer_size);
    *out_transfer_size = static_cast<u64>(transfer_size);
    R_SUCCEED();
}

Result IAppletCommonFunctions::WriteThemeStorage(
    u64 offset, InBuffer<BufferAttr_HipcAutoSelect> buffer) {
    LOG_DEBUG(Service_AM, "called, offset={} size={}", offset, buffer.size());

    std::scoped_lock lk{applet->lock};
    if (offset >= applet->theme_storage.size()) {
        R_SUCCEED();
    }

    const auto start = static_cast<std::size_t>(offset);
    const auto transfer_size =
        (std::min)(buffer.size(), applet->theme_storage.size() - start);
    std::memcpy(applet->theme_storage.data() + start, buffer.data(), transfer_size);
    R_SUCCEED();
}

Result IAppletCommonFunctions::PushToAppletBoundChannel(SharedPointer<IStorage> storage) {
    LOG_DEBUG(Service_AM, "called");

    std::scoped_lock lk{applet->lock};
    applet->applet_bound_channel.push_back(storage->GetData());
    R_SUCCEED();
}

Result IAppletCommonFunctions::TryPopFromAppletBoundChannel(
    Out<SharedPointer<IStorage>> out_storage) {
    LOG_DEBUG(Service_AM, "called");

    std::scoped_lock lk{applet->lock};
    if (applet->applet_bound_channel.empty()) {
        R_THROW(AM::ResultNoDataInChannel);
    }

    auto data = std::move(applet->applet_bound_channel.back());
    applet->applet_bound_channel.pop_back();
    *out_storage = std::make_shared<IStorage>(system, std::move(data));
    R_SUCCEED();
}

Result IAppletCommonFunctions::GetDisplayLogicalResolution(Out<s32> out_width, Out<s32> out_height) {
    LOG_DEBUG(Service_AM, "called");

    if (Settings::IsDockedMode()) {
        *out_width = static_cast<s32>(VI::DisplayResolution::DockedWidth);
        *out_height = static_cast<s32>(VI::DisplayResolution::DockedHeight);
    } else {
        *out_width = static_cast<s32>(VI::DisplayResolution::UndockedWidth);
        *out_height = static_cast<s32>(VI::DisplayResolution::UndockedHeight);
    }

    R_SUCCEED();
}

Result IAppletCommonFunctions::SetHomeButtonDoubleClickEnabled(
    bool home_button_double_click_enabled) {
    LOG_DEBUG(Service_AM, "called, home_button_double_click_enabled={}",
              home_button_double_click_enabled);
    std::scoped_lock lk{applet->lock};
    applet->home_button_double_click_enabled = home_button_double_click_enabled;
    R_SUCCEED();
}

Result IAppletCommonFunctions::GetHomeButtonDoubleClickEnabled(
    Out<bool> out_home_button_double_click_enabled) {
    LOG_DEBUG(Service_AM, "called");
    std::scoped_lock lk{applet->lock};
    *out_home_button_double_click_enabled = applet->home_button_double_click_enabled;
    R_SUCCEED();
}

Result IAppletCommonFunctions::IsHomeButtonShortPressedBlocked(
    Out<bool> out_is_home_button_short_pressed_blocked) {
    LOG_DEBUG(Service_AM, "called");
    std::scoped_lock lk{applet->lock};
    *out_is_home_button_short_pressed_blocked = applet->home_button_short_pressed_blocked;
    R_SUCCEED();
}

Result IAppletCommonFunctions::IsVrModeCurtainRequired(Out<bool> out_is_required) {
    LOG_DEBUG(Service_AM, "called");
    std::scoped_lock lk{applet->lock};
    *out_is_required = applet->vr_mode_curtain_required;
    R_SUCCEED();
}

Result IAppletCommonFunctions::IsSleepRequiredByHighTemperature(Out<bool> out_is_required) {
    LOG_DEBUG(Service_AM, "called");
    std::scoped_lock lk{applet->lock};
    *out_is_required = applet->sleep_required_by_high_temperature;
    R_SUCCEED();
}

Result IAppletCommonFunctions::IsSleepRequiredByLowBattery(Out<bool> out_is_required) {
    LOG_DEBUG(Service_AM, "called");
    std::scoped_lock lk{applet->lock};
    *out_is_required = applet->sleep_required_by_low_battery;
    R_SUCCEED();
}

Result IAppletCommonFunctions::SetDisplayMagnification(f32 x, f32 y, f32 width, f32 height) {
    LOG_DEBUG(Service_AM, "called, x={}, y={}, width={}, height={}", x, y, width,
                height);
    std::scoped_lock lk{applet->lock};
    applet->display_magnification = Common::Rectangle<f32>{x, y, x + width, y + height};
    R_SUCCEED();
}

Result IAppletCommonFunctions::SetHandlingCaptureButtonShortPressedMessageEnabledForApplet(
    bool enabled) {
    LOG_DEBUG(Service_AM, "called, enabled={}", enabled);
    std::scoped_lock lk{applet->lock};
    applet->handling_capture_button_short_pressed_message_enabled_for_applet = enabled;
    R_SUCCEED();
}

Result IAppletCommonFunctions::SetHandlingCaptureButtonLongPressedMessageEnabledForApplet(
    bool enabled) {
    LOG_DEBUG(Service_AM, "called, enabled={}", enabled);
    std::scoped_lock lk{applet->lock};
    applet->handling_capture_button_long_pressed_message_enabled_for_applet = enabled;
    R_SUCCEED();
}

Result IAppletCommonFunctions::RejectUnavailableNamedChannelAsParent(
    std::array<u8, 0x10> channel_name) {
    (void)channel_name;
    LOG_WARNING(Service_AM,
                "OpenNamedChannelAsParent rejected: named IStorageChannel backend is unavailable");
    R_RETURN(ResultUnknown);
}

Result IAppletCommonFunctions::RejectUnavailableNamedChannelAsChild(
    std::array<u8, 0x10> channel_name) {
    (void)channel_name;
    LOG_WARNING(Service_AM,
                "OpenNamedChannelAsChild rejected: named IStorageChannel backend is unavailable");
    R_RETURN(ResultUnknown);
}

Result IAppletCommonFunctions::SetApplicationCoreUsageMode(u32 core_usage_mode) {
    LOG_DEBUG(Service_AM, "called, core_usage_mode={}", core_usage_mode);
    std::scoped_lock lk{applet->lock};
    applet->application_core_usage_mode = core_usage_mode;
    R_SUCCEED();
}

Result IAppletCommonFunctions::SetCpuBoostRequestPriority(s32 priority) {
    LOG_WARNING(Service_AM, "(STUBBED) called");
    std::scoped_lock lk{applet->lock};
    applet->cpu_boost_request_priority = priority;
    R_SUCCEED();
}

Result IAppletCommonFunctions::GetCurrentApplicationId(Out<u64> out_application_id) {
    LOG_WARNING(Service_AM, "(STUBBED) called");
    *out_application_id = FileSys::GetBaseTitleID(system.GetApplicationProcessProgramID());
    R_SUCCEED();
}

Result IAppletCommonFunctions::IsSystemAppletHomeMenu(Out<bool> out_is_home_menu) {
    LOG_DEBUG(Service_AM, "called");
    std::scoped_lock lk{applet->lock};
    *out_is_home_menu = applet->applet_id == AppletId::QLaunch;
    R_SUCCEED();
}

Result IAppletCommonFunctions::SetGpuTimeSliceBoost(s64 time_span) {
    LOG_WARNING(Service_AM, "(STUBBED) called, time_span={}", time_span);
    R_SUCCEED();
}

Result IAppletCommonFunctions::SetGpuTimeSliceBoostDueToApplication(u64 boost) {
    // This is a Horizon GPU scheduling-policy hint. Encore schedules guest GPU work through
    // the PS5/RADV backend and must not reinterpret the guest time-slice request as a host
    // scheduler change.
    LOG_DEBUG(Service_AM, "called, boost={} (host GPU scheduler unchanged)", boost);
    R_SUCCEED();
}

Result IAppletCommonFunctions::Unknown350(Out<u16> out_unknown) {
    LOG_WARNING(Service_AM, "(STUBBED) called");
    *out_unknown = 0;
    R_SUCCEED();
}

} // namespace Service::AM
