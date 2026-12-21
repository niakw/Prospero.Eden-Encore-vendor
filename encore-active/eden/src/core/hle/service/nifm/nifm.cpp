// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include <filesystem>
#include <fstream>
#include "core/core.h"
#include "core/hle/kernel/k_event.h"
#include "core/hle/service/ipc_helpers.h"
#include "core/hle/service/kernel_helpers.h"
#include "core/hle/service/nifm/nifm.h"
#include "core/hle/service/sockets/encore_guest_network_policy.h"
#include "core/hle/service/server_manager.h"
#include "core/internal_network/emu_net_state.h"
#include "core/internal_network/network.h"
#include "core/internal_network/network_interface.h"
#include "core/internal_network/wifi_scanner.h"
#include "network/network.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include "common/container/unordered_map.h"
#include <common/settings.h>

#ifdef _WIN32
#include <windows.h>
#undef CreateEvent
#pragma push_macro("interface")
#undef interface
#include <wlanapi.h>
#pragma pop_macro("interface")
#ifdef _MSC_VER
#pragma comment(lib, "wlanapi.lib")
#endif
#endif

namespace {

// Avoids name conflict with Windows' CreateEvent macro.
[[nodiscard]] Kernel::KEvent* CreateKEvent(Service::KernelHelpers::ServiceContext& service_context,
                                           std::string&& name) {
    return service_context.CreateEvent(std::move(name));
}

} // Anonymous namespace

namespace Service::NIFM {

static u128 MakeUuidFromName(std::string_view name) {
    constexpr u64 kOff = 0xcbf29ce484222325ULL;
    constexpr u64 kPrime = 0x100000001b3ULL;

    u64 h1 = kOff;
    u64 h2 = kOff ^ 0x9e3779b97f4a7c15ULL;

    for (unsigned char c : name) {
        h1 ^= c;
        h1 *= kPrime;

        h2 ^= static_cast<u8>(c ^ 0x5A);
        h2 *= kPrime;
    }
    if (h1 == 0 && h2 == 0)
        h1 = 1;

    return {h1, h2};
}

// This is nn::nifm::RequestState
enum class RequestState : u32 {
    NotSubmitted = 1,
    Invalid = 1, ///< The duplicate 1 is intentional; it means both not submitted and error on HW.
    OnHold = 2,
    Accepted = 3,
    Blocking = 4,
};

// This is nn::nifm::NetworkInterfaceType
enum class NetworkInterfaceType : u32 {
    Invalid = 0,
    WiFi_Ieee80211 = 1,
    Ethernet = 2,
};

enum class InternetConnectionStatus : u8 {
    ConnectingUnknown1,
    ConnectingUnknown2,
    ConnectingUnknown3,
    ConnectingUnknown4,
    Connected,
};

// This is nn::nifm::NetworkProfileType
enum class NetworkProfileType : u32 {
    User,
    SsidList,
    Temporary,
};

// This is nn::nifm::IpAddressSetting
struct IpAddressSetting {
    bool is_automatic{};
    Network::IPv4Address ip_address{};
    Network::IPv4Address subnet_mask{};
    Network::IPv4Address default_gateway{};
};
static_assert(sizeof(IpAddressSetting) == 0xD, "IpAddressSetting has incorrect size.");

// This is nn::nifm::DnsSetting
struct DnsSetting {
    bool is_automatic{};
    Network::IPv4Address primary_dns{};
    Network::IPv4Address secondary_dns{};
};
static_assert(sizeof(DnsSetting) == 0x9, "DnsSetting has incorrect size.");

// This is nn::nifm::detail::sf::AccessPointDataOld (command 11 on >= 4.0.0,
// and AccessPointData on older firmware). The ABI remains 0x34 bytes.
struct AccessPointDataOld {
    u8 ssid_len;
    char ssid[0x20];
    u8 unk_pad[11];
    u8 strength;
    u8 unknown_2d;
    u16 channel;
    u8 authentication;
    u8 encryption;
    u8 is_connectable;
    u8 is_available;
};
static_assert(sizeof(AccessPointDataOld) == 0x34, "AccessPointDataOld has incorrect size.");

// This is nn::nifm::detail::sf::AccessPointData (for >= 19.0.0)
struct AccessPointDataV3 {
    u8 ssid_len;     // Length of SSID
    char ssid[0x20]; // SSID Name (not null-terminated)
    u8 unk_pad[11];  // Unk
    u8 strength;     // 0-3 = Signal Strengh Bar
    u8 pad2[3];      // Unk 3 bytes
    u8 visible;      // 0 = Hidden, 1 = Shows up in UI
    u8 has_password; // 0 = Open, 1 = Password Protected
    u8 uk1;          // Unk
    u8 is_available; // 0 = Gray, 1 = Connectable
};
static_assert(sizeof(AccessPointDataV3) == 52, "AccessPointData18 must be 64 bytes");

// This is nn::nifm::AuthenticationSetting
struct AuthenticationSetting {
    bool is_enabled{};
    std::array<char, 0x20> user{};
    std::array<char, 0x20> password{};
};
static_assert(sizeof(AuthenticationSetting) == 0x41, "AuthenticationSetting has incorrect size.");

// This is nn::nifm::ProxySetting
struct ProxySetting {
    bool is_enabled{};
    INSERT_PADDING_BYTES(1);
    u16 port{};
    std::array<char, 0x64> proxy_server{};
    AuthenticationSetting authentication{};
    INSERT_PADDING_BYTES(1);
};
static_assert(sizeof(ProxySetting) == 0xAA, "ProxySetting has incorrect size.");

// This is nn::nifm::IpSettingData
struct IpSettingData {
    IpAddressSetting ip_address_setting{};
    DnsSetting dns_setting{};
    ProxySetting proxy_setting{};
    u16 mtu{};
};
static_assert(sizeof(IpSettingData) == 0xC2, "IpSettingData has incorrect size.");

struct SfWirelessSettingData {
    u8 ssid_length{};
    std::array<char, 0x20> ssid{};
    u8 unknown_1{};
    u8 unknown_2{};
    u8 is_secured{};
    std::array<char, 0x41> passphrase{};
};
static_assert(sizeof(SfWirelessSettingData) == 0x65, "SfWirelessSettingData has incorrect size.");

struct NifmWirelessSettingData {
    u8 ssid_length{};
    std::array<char, 0x21> ssid{};
    u8 unknown_1{};
    INSERT_PADDING_BYTES(1);
    u32 unknown_2{};
    u32 unknown_3{};
    std::array<char, 0x41> passphrase{};
    INSERT_PADDING_BYTES(3);
};
static_assert(sizeof(NifmWirelessSettingData) == 0x70,
              "NifmWirelessSettingData has incorrect size.");

// This is nn::nifm::detail::sf::NetworkProfileData
#pragma pack(push, 1)
struct SfNetworkProfileData {
    IpSettingData ip_setting_data{};
    u128 uuid{};
    std::array<char, 0x40> network_name{};
    u8 profile_type;
    u8 interface_type;
    u8 is_auto_connect;
    u8 is_large_capacity;
    SfWirelessSettingData wireless_setting_data{};
    INSERT_PADDING_BYTES(1);
};
#pragma pack(pop)
static_assert(sizeof(SfNetworkProfileData) == 0x17C, "SfNetworkProfileData has incorrect size.");

// This is nn::nifm::NetworkProfileData
#pragma pack(push, 1)
struct NifmNetworkProfileData {
    u128 uuid{};
    std::array<char, 0x40> network_name{};
    NetworkProfileType network_profile_type{};
    NetworkInterfaceType network_interface_type{};
    bool is_auto_connect{};
    bool is_large_capacity{};
    INSERT_PADDING_BYTES(2);
    NifmWirelessSettingData wireless_setting_data{};
    IpSettingData ip_setting_data{};
};
#pragma pack(pop)
static_assert(sizeof(NifmNetworkProfileData) == 0x18E, "NifmNetworkProfileData has incorrect size.");

struct PendingProfile {
    u128 uuid{};
    std::array<char, 0x21> ssid{};
    u8 ssid_len{};
    std::array<char, 0x41> passphrase{};
};

constexpr Result ResultPendingConnection{ErrorModule::NIFM, 111};
constexpr Result ResultInvalidInput{ErrorModule::NIFM, 112};
constexpr Result ResultAppletLaunchNotRequired{ErrorModule::NIFM, 180};
constexpr Result ResultNetworkCommunicationDisabled{ErrorModule::NIFM, 1111};

static std::mutex g_scan_mtx;
static std::vector<Network::ScanData> g_last_scan_results;
static std::atomic<u32> g_next_client_id{1};
static std::atomic<u32> g_accepted_foreground_requests{0};
static std::mutex g_accepted_requests_mtx;
static std::unordered_map<u32, u32> g_accepted_requests_by_client;
static std::mutex g_profile_mtx;
static std::mutex g_default_ip_setting_mtx;
static std::optional<IpSettingData> g_default_ip_setting;

void AdjustAcceptedRequestForClient(u32 client_id, bool accepted) {
    std::scoped_lock lk{g_accepted_requests_mtx};
    auto it = g_accepted_requests_by_client.find(client_id);
    if (accepted) {
        if (it == g_accepted_requests_by_client.end()) {
            g_accepted_requests_by_client.emplace(client_id, 1);
        } else {
            ++it->second;
        }
        return;
    }

    if (it == g_accepted_requests_by_client.end()) {
        return;
    }
    if (it->second <= 1) {
        g_accepted_requests_by_client.erase(it);
    } else {
        --it->second;
    }
}

[[nodiscard]] bool HasAcceptedRequestForClient(u32 client_id) {
    std::scoped_lock lk{g_accepted_requests_mtx};
    const auto it = g_accepted_requests_by_client.find(client_id);
    return it != g_accepted_requests_by_client.end() && it->second != 0;
}
static std::optional<PendingProfile> g_pending_profile;

class IScanRequest final : public ServiceFramework<IScanRequest> {
public:
    explicit IScanRequest(Core::System& system_)
        : ServiceFramework{system_, "IScanRequest"}, svc_ctx{system_, "IScanRequest"} {

        static const FunctionInfo functions[] = {
            {0, &IScanRequest::Submit, "Submit"},
            {1, &IScanRequest::IsProcessing, "IsProcessing"},
            {2, &IScanRequest::GetResult, "GetResult"},
            {3, &IScanRequest::GetSystemEventReadableHandle, "GetSystemEventReadableHandle"},
            {4, &IScanRequest::SetChannels, "SetChannels"},
        };
        RegisterHandlers(functions);

        evt_scan_complete = CreateKEvent(svc_ctx, "IScanRequest:Complete");
        evt_processing = CreateKEvent(svc_ctx, "IScanRequest:Processing");
    }

    ~IScanRequest() override {
        // WorkerThread can still publish scan results and signal evt_scan_complete.
        // Drain it before releasing either event or the service context.
        if (worker.joinable()) {
            worker.join();
        }
        state.store(State::Idle);
        svc_ctx.CloseEvent(evt_scan_complete);
        svc_ctx.CloseEvent(evt_processing);
    }

private:
    std::vector<Network::ScanData> scan_results;


    void Submit(HLERequestContext& ctx) {

        if (state.load() == State::Finished) {
            if (worker.joinable())
                worker.join();

            state.store(State::Idle);
            worker_result.store(ResultPendingConnection);
        }

        if (state.load() != State::Idle) {
            IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
            return;
        }

        state.store(State::Processing);
        evt_processing->Signal(system.Kernel());

        worker = std::thread(&IScanRequest::WorkerThread, this);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void IsProcessing(HLERequestContext& ctx) {
        const bool processing = state.load() == State::Processing;
        IPC::ResponseBuilder rb{ctx, 3};
        rb.Push(ResultSuccess);
        rb.Push<u8>(processing);
    }

    void GetResult(HLERequestContext& ctx) {
        const Result rc = worker_result.load();
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(rc);
    }

    void GetSystemEventReadableHandle(HLERequestContext& ctx) {
        IPC::ResponseBuilder rb{ctx, 2, 2};
        rb.Push(ResultSuccess);
        rb.PushCopyObjects(ctx, evt_scan_complete->GetReadableEvent(),
                           evt_processing->GetReadableEvent());
    }

    void SetChannels(HLERequestContext& ctx) {
        const auto channel_buffer = ctx.ReadBuffer();
        LOG_WARNING(Service_NIFM,
                    "SetChannels unavailable: native scanner has no channel metadata, bytes={}",
                    channel_buffer.size());
        IPC::ResponseBuilder{ctx, 2}.Push(IPC::ResultNotSupported);
    }

    enum class State { Idle, Processing, Finished };

    void WorkerThread() {
        using namespace std::chrono_literals;

        scan_results = Network::ScanWifiNetworks(3s);

        {
            std::scoped_lock lk{g_scan_mtx};
            g_last_scan_results = scan_results;
        }

        // choose result code
        const bool ok = !scan_results.empty();
        Finish(ok ? ResultSuccess : ResultPendingConnection);
    }

    void Finish(Result rc) {
        worker_result.store(rc);
        state.store(State::Finished);
        evt_scan_complete->Signal(system.Kernel());
    }

    KernelHelpers::ServiceContext svc_ctx;

    Kernel::KEvent* evt_scan_complete{};
    Kernel::KEvent* evt_processing{};
    std::thread worker;
    std::atomic<State> state{State::Idle};
    std::atomic<Result> worker_result{ResultPendingConnection};
};

class IRequest final : public ServiceFramework<IRequest> {
public:
    explicit IRequest(Core::System& system_, u32 client_id_)
        : ServiceFramework{system_, "IRequest"}, service_context{system_, "IRequest"},
          client_id{client_id_} {
        static const FunctionInfo functions[] = {
            {0, &IRequest::GetRequestState, "GetRequestState"},
            {1, &IRequest::GetResult, "GetResult"},
            {2, &IRequest::GetSystemEventReadableHandles, "GetSystemEventReadableHandles"},
            {3, &IRequest::Cancel, "Cancel"},
            {4, &IRequest::Submit, "Submit"},
            {5, &IRequest::SetRequirement, "SetRequirement"},
            {6, &IRequest::SetRequirementPreset, "SetRequirementPreset"},
            {8, &IRequest::SetPriority, "SetPriority"},
            {9, &IRequest::SetNetworkProfileId, "SetNetworkProfileId"},
            {10, &IRequest::SetRejectable, "SetRejectable"},
            {11, &IRequest::SetConnectionConfirmationOption, "SetConnectionConfirmationOption"},
            {12, &IRequest::SetPersistent, "SetPersistent"},
            {13, &IRequest::SetInstant, "SetInstant"},
            {14, &IRequest::SetSustainable, "SetSustainable"},
            {15, &IRequest::SetRawPriority, "SetRawPriority"},
            {16, &IRequest::SetGreedy, "SetGreedy"},
            {17, &IRequest::SetSharable, "SetSharable"},
            {18, &IRequest::SetRequirementByRevision, "SetRequirementByRevision"},
            {19, &IRequest::GetRequirement, "GetRequirement"},
            {20, &IRequest::GetRevision, "GetRevision"},
            {21, &IRequest::GetAppletInfo, "GetAppletInfo"},
            {22, &IRequest::GetAdditionalInfo, "GetAdditionalInfo"},
            {23, &IRequest::SetKeptInSleep, "SetKeptInSleep"},
            {24, &IRequest::RegisterSocketDescriptor, "RegisterSocketDescriptor"},
            {25, &IRequest::UnregisterSocketDescriptor, "UnregisterSocketDescriptor"},
            {26, &IRequest::RejectUnsupportedNetworkAccessStatus, "GetNetworkAccessStatus"}, //21.0.0+
        };
        RegisterHandlers(functions);

        event1 = CreateKEvent(service_context, "IRequest:Event1");
        event2 = CreateKEvent(service_context, "IRequest:Event2");
        state = RequestState::NotSubmitted;
    }

    ~IRequest() override {
        {
            std::scoped_lock lk{state_lock};
            if (state == RequestState::Accepted) {
                g_accepted_foreground_requests.fetch_sub(1, std::memory_order_relaxed);
                AdjustAcceptedRequestForClient(client_id, false);
            }
        }
        service_context.CloseEvent(event1);
        service_context.CloseEvent(event2);
    }

private:
    void RejectUnsupportedNetworkAccessStatus(HLERequestContext& ctx) {
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(IPC::ResultNotSupported);
    }

    [[nodiscard]] bool HasConnection() const {
        return !Eden::Encore::kGuestNetworkOffline &&
               Network::GetHostIPv4Address().has_value() &&
               !Settings::values.airplane_mode.GetValue();
    }

    void Submit(HLERequestContext& ctx) {
        LOG_DEBUG(Service_NIFM, "called");

        std::scoped_lock lk{state_lock};
        if (state != RequestState::Accepted) {
            UpdateState(RequestState::OnHold);
        }

        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess);
    }

    void GetRequestState(HLERequestContext& ctx) {
        LOG_DEBUG(Service_NIFM, "called");

        RequestState reported_state;
        {
            std::scoped_lock lk{state_lock};
            const auto has_connection = HasConnection();
            if (state == RequestState::Accepted && !has_connection) {
                UpdateState(persistent ? RequestState::OnHold : RequestState::Invalid);
            }

            reported_state = state;
            if (state == RequestState::OnHold) {
                // Persistent requests remain OnHold while connectivity is absent and
                // become Accepted again once the host network returns.
                if (has_connection) {
                    UpdateState(RequestState::Accepted);
                } else if (!persistent) {
                    UpdateState(RequestState::Invalid);
                }
            }
        }

        IPC::ResponseBuilder rb{ctx, 3};
        rb.Push(ResultSuccess);
        rb.PushEnum(reported_state);
    }

    void SetRequirement(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        requirement = rp.PopRaw<std::array<u8, 0x24>>();

        LOG_DEBUG(Service_NIFM, "stored HOS23 0x24-byte request requirement");

        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess);
    }

    void GetRequirement(HLERequestContext& ctx) {
        LOG_DEBUG(Service_NIFM, "returning stored HOS23 request requirement");

        IPC::ResponseBuilder rb{ctx, 11};
        rb.Push(ResultSuccess);
        rb.PushRaw(requirement);
    }

    void SetRequirementPreset(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const auto preset = rp.Pop<u32>();

        // Horizon uses this preset to tune policy inside NIFM. Encore has no separate Nintendo
        // policy daemon: IRequest evaluates the actual host link and the explicit requirement
        // fields directly, so accepting a preset has no additional host-side action.
        LOG_DEBUG(Service_NIFM, "called, preset={} (host-policy no-op)", preset);

        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess);
    }

    void SetNetworkProfileId(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        network_profile_id = rp.PopRaw<u128>();
        LOG_DEBUG(Service_NIFM, "called, profile_id={:016x}{:016x}",
                  (*network_profile_id)[1], (*network_profile_id)[0]);

        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess);
    }

    void GetResult(HLERequestContext& ctx) {
        LOG_DEBUG(Service_NIFM, "called");

        Result result;
        {
            std::scoped_lock lk{state_lock};
            const auto has_connection = HasConnection();
            if (state == RequestState::Accepted && !has_connection) {
                UpdateState(persistent ? RequestState::OnHold : RequestState::Invalid);
            }

            switch (state) {
            case RequestState::NotSubmitted:
                result = has_connection ? ResultSuccess : ResultNetworkCommunicationDisabled;
                break;
            case RequestState::OnHold:
                if (has_connection) {
                    UpdateState(RequestState::Accepted);
                } else if (!persistent) {
                    UpdateState(RequestState::Invalid);
                }
                result = ResultPendingConnection;
                break;
            case RequestState::Accepted:
            default:
                result = ResultSuccess;
                break;
            }
        }

        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(result);
    }

    void GetSystemEventReadableHandles(HLERequestContext& ctx) {
        LOG_DEBUG(Service_NIFM, "called");

        IPC::ResponseBuilder rb{ctx, 2, 2};
        rb.Push(ResultSuccess);
        rb.PushCopyObjects(ctx, event1->GetReadableEvent(), event2->GetReadableEvent());
    }

    void Cancel(HLERequestContext& ctx) {
        LOG_DEBUG(Service_NIFM, "called");

        {
            std::scoped_lock lk{state_lock};
            UpdateState(RequestState::NotSubmitted);
        }

        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess);
    }

    void SetPriority(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const auto value = rp.Pop<u8>();
        {
            std::scoped_lock lk{state_lock};
            priority = value;
        }
        LOG_DEBUG(Service_NIFM, "priority={}", value);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void SetRejectable(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const bool value = rp.Pop<u8>() != 0;
        {
            std::scoped_lock lk{state_lock};
            rejectable = value;
        }
        LOG_DEBUG(Service_NIFM, "rejectable={}", value);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void SetInstant(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const bool value = rp.Pop<u8>() != 0;
        {
            std::scoped_lock lk{state_lock};
            instant = value;
        }
        LOG_DEBUG(Service_NIFM, "instant={}", value);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void SetSustainable(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const bool enabled = rp.Pop<u8>() != 0;
        const auto value = rp.Pop<u8>();
        {
            std::scoped_lock lk{state_lock};
            sustainable = enabled;
            sustainable_priority = value;
        }
        LOG_DEBUG(Service_NIFM, "sustainable={}, priority={}", enabled, value);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void SetRawPriority(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const auto value = rp.Pop<u8>();
        {
            std::scoped_lock lk{state_lock};
            raw_priority = value;
        }
        LOG_DEBUG(Service_NIFM, "raw_priority={}", value);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void SetGreedy(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const bool value = rp.Pop<u8>() != 0;
        {
            std::scoped_lock lk{state_lock};
            greedy = value;
        }
        LOG_DEBUG(Service_NIFM, "greedy={}", value);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void SetSharable(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const bool value = rp.Pop<u8>() != 0;
        {
            std::scoped_lock lk{state_lock};
            sharable = value;
        }
        LOG_DEBUG(Service_NIFM, "sharable={}", value);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void SetRequirementByRevision(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const auto value = rp.Pop<u32>();
        {
            std::scoped_lock lk{state_lock};
            requirement_revision = value;
        }
        LOG_DEBUG(Service_NIFM, "requirement_revision={}", value);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void GetRevision(HLERequestContext& ctx) {
        u32 value{};
        {
            std::scoped_lock lk{state_lock};
            value = requirement_revision;
        }
        LOG_DEBUG(Service_NIFM, "requirement_revision={}", value);
        IPC::ResponseBuilder rb{ctx, 3};
        rb.Push(ResultSuccess);
        rb.Push(value);
    }

    void GetAdditionalInfo(HLERequestContext& ctx) {
        LOG_WARNING(Service_NIFM,
                    "Rejected IRequest::GetAdditionalInfo: Horizon 0x410-byte payload is not modeled");
        IPC::ResponseBuilder{ctx, 2}.Push(ResultUnknown);
    }

    void SetKeptInSleep(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const bool value = rp.Pop<u8>() != 0;
        {
            std::scoped_lock lk{state_lock};
            kept_in_sleep = value;
        }
        LOG_DEBUG(Service_NIFM, "kept_in_sleep={}", value);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void RegisterSocketDescriptor(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const auto descriptor = rp.Pop<u32>();
        {
            std::scoped_lock lk{state_lock};
            socket_descriptors.insert(descriptor);
        }
        LOG_DEBUG(Service_NIFM, "registered socket descriptor={}", descriptor);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void UnregisterSocketDescriptor(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const auto descriptor = rp.Pop<u32>();
        {
            std::scoped_lock lk{state_lock};
            socket_descriptors.erase(descriptor);
        }
        LOG_DEBUG(Service_NIFM, "unregistered socket descriptor={}", descriptor);
        IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
    }

    void SetPersistent(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        persistent = rp.Pop<u8>() != 0;
        LOG_DEBUG(Service_NIFM, "persistent={}", persistent);

        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess);
    }

    void SetConnectionConfirmationOption(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const auto option = rp.Pop<u8>();

        // Encore does not launch Horizon's network-confirmation applet. The request state is
        // driven by the real host connectivity result, matching implementations that accept
        // this policy setter without synthesizing a confirmation UI.
        LOG_DEBUG(Service_NIFM, "called, option={} (no confirmation applet backend)", option);

        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultSuccess);
    }

    void GetAppletInfo(HLERequestContext& ctx) {
        IPC::RequestParser rp{ctx};
        const auto theme_color = rp.Pop<u32>();

        // No Horizon network/error applet is launched by Encore. Returning the dedicated NIFM
        // result is preferable to fabricating applet id/mode/output bytes.
        LOG_DEBUG(Service_NIFM, "called, theme_color={:#x}; applet launch not required", theme_color);

        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(ResultAppletLaunchNotRequired);
    }

    void UpdateState(RequestState new_state) {
        LOG_DEBUG(Service_NIFM, "state {} -> {}", state, new_state);

        const bool was_accepted = state == RequestState::Accepted;
        const bool is_accepted = new_state == RequestState::Accepted;
        if (was_accepted != is_accepted) {
            if (is_accepted) {
                g_accepted_foreground_requests.fetch_add(1, std::memory_order_relaxed);
                AdjustAcceptedRequestForClient(client_id, true);
            } else {
                g_accepted_foreground_requests.fetch_sub(1, std::memory_order_relaxed);
                AdjustAcceptedRequestForClient(client_id, false);
            }
        }

        state = new_state;
        event1->Signal(system.Kernel());
    }

    KernelHelpers::ServiceContext service_context;

    std::mutex state_lock;
    RequestState state;
    u32 client_id{};
    std::optional<u128> network_profile_id;
    std::array<u8, 0x24> requirement{};
    bool persistent{};
    u8 priority{};
    bool rejectable{};
    bool instant{};
    bool sustainable{};
    u8 sustainable_priority{};
    u8 raw_priority{};
    bool greedy{};
    bool sharable{};
    u32 requirement_revision{};
    bool kept_in_sleep{};
    std::unordered_set<u32> socket_descriptors;

    Kernel::KEvent* event1;
    Kernel::KEvent* event2;

    std::thread connect_worker;
    std::atomic<bool> connect_done{false};
    std::atomic<Result> connect_result{ResultPendingConnection};
};

class INetworkProfile final : public ServiceFramework<INetworkProfile> {
public:
    explicit INetworkProfile(Core::System& system_) : ServiceFramework{system_, "INetworkProfile"} {
        static const FunctionInfo functions[] = {
            {0, &INetworkProfile::RejectUnsupportedProfileMutation, "Update"},
            {1, &INetworkProfile::RejectUnsupportedProfileMutation, "PersistOld"},
            {2, &INetworkProfile::RejectUnsupportedProfileMutation, "Persist"},
        };
        RegisterHandlers(functions);
    }
private:
    void RejectUnsupportedProfileMutation(HLERequestContext& ctx) {
        // Host network profile persistence is intentionally not exposed as guest
        // writable Switch configuration.
        IPC::ResponseBuilder rb{ctx, 2};
        rb.Push(IPC::ResultNotSupported);
    }

};

void IGeneralService::GetClientId(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "called, client_id={}", client_id);

    // nn::nifm::ClientId is a 4-byte object written through a type-0x1A output buffer.
    ctx.WriteBuffer(client_id);

    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void IGeneralService::CreateScanRequest(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "called");

    IPC::ResponseBuilder rb{ctx, 2, 0, 1};

    rb.Push(ResultSuccess);
    rb.PushIpcInterface<IScanRequest>(ctx, system);
}

void IGeneralService::CreateRequest(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "called");

    IPC::ResponseBuilder rb{ctx, 2, 0, 1};

    rb.Push(ResultSuccess);
    rb.PushIpcInterface<IRequest>(ctx, system, client_id);
}

void IGeneralService::GetCurrentNetworkProfile(HLERequestContext& ctx) {

    Network::RefreshFromHost();
    const auto net_iface = Network::GetSelectedNetworkInterface();
    const auto& st = Network::EmuNetState::Get();

    SfNetworkProfileData profile{};

    if (st.connected) {

        profile.ip_setting_data.ip_address_setting.is_automatic = true;
        profile.ip_setting_data.ip_address_setting.ip_address = st.ip;
        profile.ip_setting_data.ip_address_setting.subnet_mask = st.mask;
        profile.ip_setting_data.ip_address_setting.default_gateway = st.gw;

        profile.ip_setting_data.dns_setting.is_automatic = true;
        profile.ip_setting_data.dns_setting.primary_dns = {1, 1, 1, 1};
        profile.ip_setting_data.dns_setting.secondary_dns = {1, 0, 0, 1},

        profile.uuid = MakeUuidFromName(st.ssid);
        profile.profile_type = static_cast<u8>(NetworkProfileType::User);
        profile.interface_type = static_cast<u8>(st.via_wifi ? NetworkInterfaceType::WiFi_Ieee80211
                                                             : NetworkInterfaceType::Ethernet);

        std::strncpy(profile.network_name.data(), st.ssid, sizeof(profile.network_name) - 1);

        if (auto room_member = Network::GetRoomMember().lock()) {
            if (room_member->IsConnected()) {
                profile.ip_setting_data.ip_address_setting.ip_address =
                    room_member->GetFakeIpAddress();
            }
            profile.ip_setting_data.dns_setting.secondary_dns = {8, 8, 8, 8};
        }

        if (st.via_wifi) {
            profile.wireless_setting_data.ssid_length = static_cast<u8>(std::strlen(st.ssid));
            std::memcpy(profile.wireless_setting_data.ssid.data(), st.ssid,
                        profile.wireless_setting_data.ssid_length);
        }
    }

    ctx.WriteBuffer(profile);

    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void IGeneralService::EnumerateNetworkInterfaces(HLERequestContext& ctx) {

    using Network::HostAdapterKind;

    const auto adapters = Network::GetAvailableNetworkInterfaces();
    constexpr size_t kEntry = 0x3F0;

    std::vector<u8> blob(adapters.size() * kEntry, 0);

    for (size_t i = 0; i < adapters.size(); ++i) {
        const auto& host = adapters[i];
        u8* const base = blob.data() + i * kEntry;

        *reinterpret_cast<u32*>(base + 0x0) = host.kind == HostAdapterKind::Wifi ? 1u : 2u;
        *reinterpret_cast<u32*>(base + 0x4) = 1u;

        *reinterpret_cast<in_addr*>(base + 0x18) = host.ip_address;
        *reinterpret_cast<in_addr*>(base + 0x1C) = host.subnet_mask;
        *reinterpret_cast<in_addr*>(base + 0x20) = host.gateway;

        std::string name_utf8 = host.name;
        name_utf8.resize(0x110, '\0');
        std::memcpy(base + 0x2E0, name_utf8.data(), 0x110);
    }

    const size_t guest_bytes = ctx.GetWriteBufferSize();
    if (guest_bytes && !blob.empty())
        ctx.WriteBuffer(blob.data(), (std::min)(guest_bytes, blob.size()));

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push<u32>(static_cast<u32>(adapters.size()));
}

void IGeneralService::EnumerateNetworkProfiles(HLERequestContext& ctx) {
    const auto adapter = Network::GetSelectedNetworkInterface();

    if (!adapter) {
        IPC::ResponseBuilder rb{ctx, 3};
        rb.Push(ResultSuccess);
        rb.Push(0);
        return;
    }

    const u32 count = static_cast<u32>(1);

    std::vector<u128> uuids;
    uuids.reserve(count);

    uuids.push_back(MakeUuidFromName(adapter.value().name));

    const size_t guest_sz = ctx.GetWriteBufferSize();
    if (guest_sz && uuids.size()) {
        const size_t to_copy = (std::min)(guest_sz, uuids.size() * sizeof(u128));
        ctx.WriteBuffer(uuids.data(), to_copy);
    }

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push(count);
}

void IGeneralService::GetNetworkProfile(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "GetNetworkProfile called");

    IPC::RequestParser rp{ctx};

    ASSERT_MSG(ctx.GetWriteBufferSize() == sizeof(SfNetworkProfileData),
               "Caller expects SfNetworkProfileData (0x17C bytes)");

    const auto net_iface = Network::GetSelectedNetworkInterface();

    SfNetworkProfileData profile = [&] {
        if (!net_iface) {
            return SfNetworkProfileData{};
        }

        const auto& net_state = Network::EmuNetState::Get();

        std::array<char, 0x40> net_name{};
        const size_t ssid_len = std::min<size_t>(std::strlen(net_state.ssid), net_name.size());
        std::memcpy(net_name.data(), net_state.ssid, ssid_len);

        SfWirelessSettingData wifi{};
        wifi.ssid_length =
            static_cast<u8>(std::min<size_t>(std::strlen(net_state.ssid), net_name.size()));
        wifi.is_secured = !net_state.secure; // somehow reversed
        wifi.passphrase = {"password"};
        std::memcpy(wifi.ssid.data(), net_state.ssid, wifi.ssid_length);

        LOG_INFO(Service_NIFM, "ssid={} lenght={}", wifi.ssid, wifi.ssid_length);

        return SfNetworkProfileData{
            .ip_setting_data{
                .ip_address_setting{
                    .is_automatic = true,
                    .ip_address{Network::TranslateIPv4(net_iface->ip_address)},
                    .subnet_mask{Network::TranslateIPv4(net_iface->subnet_mask)},
                    .default_gateway{Network::TranslateIPv4(net_iface->gateway)},
                },
                .dns_setting{
                    .is_automatic = true,
                    .primary_dns{1, 1, 1, 1},
                    .secondary_dns{1, 0, 0, 1},
                },
                .proxy_setting{
                    .is_enabled = false,
                },
                .mtu = 1500,
            },
            .uuid{MakeUuidFromName(net_state.ssid)},
            .network_name{net_name},
            .profile_type = static_cast<u8>(NetworkProfileType::User),
            .interface_type = static_cast<u8>(net_iface->kind == Network::HostAdapterKind::Wifi
                                                  ? NetworkInterfaceType::WiFi_Ieee80211
                                                  : NetworkInterfaceType::Ethernet),
            .wireless_setting_data{wifi}};
    }();

    if (auto room_member = Network::GetRoomMember().lock()) {
        if (room_member->IsConnected()) {
            profile.ip_setting_data.ip_address_setting.ip_address = room_member->GetFakeIpAddress();
        }
    }

    ctx.WriteBuffer(profile);

    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
    rb.PushIpcInterface<INetworkProfile>(ctx, system);
}

void IGeneralService::SetNetworkProfile(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "SetNetworkProfile called");

    if (!ctx.CanReadBuffer(0) || ctx.GetReadBufferSize() < sizeof(NifmNetworkProfileData)) {
        IPC::ResponseBuilder{ctx, 2}.Push(ResultInvalidInput);
        return;
    }

    const auto data = ctx.ReadBufferCopy(0);
    const auto* np = reinterpret_cast<const NifmNetworkProfileData*>(data.data());

    PendingProfile prof{};
    prof.uuid = np->uuid;
    const auto& wireless = np->wireless_setting_data;
    prof.ssid_len = wireless.ssid_length;
    if (prof.ssid_len >= prof.ssid.size() || prof.ssid_len > wireless.ssid.size()) {
        IPC::ResponseBuilder{ctx, 2}.Push(ResultInvalidInput);
        return;
    }

    std::memcpy(prof.ssid.data(), wireless.ssid.data(), prof.ssid_len);
    prof.ssid[prof.ssid_len] = '\0';
    std::memcpy(prof.passphrase.data(), wireless.passphrase.data(), sizeof(prof.passphrase));

    {
        std::scoped_lock lk{g_profile_mtx};
        g_pending_profile = prof;
    }

    IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
}

void IGeneralService::RemoveNetworkProfile(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const auto profile_id = rp.PopRaw<u128>();

    {
        std::scoped_lock lk{g_profile_mtx};
        if (g_pending_profile && g_pending_profile->uuid == profile_id) {
            g_pending_profile.reset();
        }
    }

    LOG_DEBUG(Service_NIFM, "called, profile_id={:016x}{:016x}",
              profile_id[1], profile_id[0]);
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void IGeneralService::GetScanData(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "GetScanDataOld called");

    std::scoped_lock lk{g_scan_mtx};
    const auto& scans = g_last_scan_results;

    const std::size_t guest_bytes = ctx.GetWriteBufferSize();
    const std::size_t max_rows = guest_bytes / sizeof(AccessPointDataOld);
    const std::size_t rows_copy = std::min<std::size_t>(scans.size(), max_rows);

    std::vector<AccessPointDataOld> rows(rows_copy);
    const auto to_bars = [](u8 q) {
        return static_cast<u8>((q + 16) / 33);
    };

    for (std::size_t i = 0; i < rows_copy; ++i) {
        const auto& scan = scans[i];
        auto& ap = rows[i];

        ap.ssid_len = std::min<u8>(scan.ssid_len, sizeof(ap.ssid));
        std::memcpy(ap.ssid, scan.ssid, ap.ssid_len);
        ap.strength = to_bars(scan.quality);
        // The current host scanner does not expose channel/auth/cipher yet.
        // Keep those ABI fields zero rather than synthesizing Nintendo values.
        ap.is_connectable = (scan.flags & 1) != 0 ? 1 : 0;
        ap.is_available = 1;
    }

    if (rows_copy != 0) {
        ctx.WriteBuffer(rows.data(), rows_copy * sizeof(AccessPointDataOld));
    }

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push(static_cast<u32>(scans.size()));
}

void IGeneralService::GetScanDataV2(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};

    std::scoped_lock lk{g_scan_mtx};
    const auto& scans = g_last_scan_results;

    const auto& net_state = Network::EmuNetState::Get();

    const std::size_t guest_bytes = ctx.GetWriteBufferSize();
    const std::size_t max_rows = guest_bytes / sizeof(AccessPointDataV3);
    const std::size_t rows_copy = std::min<std::size_t>(scans.size(), max_rows);

    std::vector<AccessPointDataV3> rows;
    rows.resize(rows_copy);

    auto to_bars = [](u8 q) {
        return static_cast<u8>((q + 16) / 33); // quick maths
    };

    for (std::size_t i = 0; i < rows_copy; ++i) {
        const Network::ScanData& s = scans[i];
        auto& ap = rows[i];

        ap.ssid_len = s.ssid_len;
        std::memcpy(ap.ssid, s.ssid, s.ssid_len);
        ap.strength = to_bars(s.quality);

        bool is_connected = std::strncmp(net_state.ssid, ap.ssid, ap.ssid_len) == 0 &&
                            net_state.ssid[ap.ssid_len] == '\0';

        ap.visible = (is_connected) ? 0 : 1;
        ap.has_password = (s.flags & 2) ? 2 : 1;
        ap.is_available = 1;
    }

    if (rows_copy)
        ctx.WriteBuffer(rows.data(), rows_copy * sizeof(AccessPointDataV3));

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push(static_cast<u32>(scans.size()));
}

void IGeneralService::IsNetworkEmulationFeatureEnabled(HLERequestContext& ctx) {
    // Encore has no host-side NIFM network-emulation engine or emulation profiles.
    LOG_DEBUG(Service_NIFM, "called, enabled=false");
    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push<u8>(false);
}

void IGeneralService::SelectActiveNetworkEmulationProfileIdForDebug(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const auto profile_id = rp.Pop<u32>();
    LOG_WARNING(Service_NIFM,
                "Rejected network-emulation debug profile selection, profile_id={:#x}",
                profile_id);
    IPC::ResponseBuilder{ctx, 2}.Push(ResultUnknown);
}

void IGeneralService::IsRewriteFeatureEnabled(HLERequestContext& ctx) {
    // Encore does not install or execute Nintendo NIFM rewrite rules.
    LOG_DEBUG(Service_NIFM, "called, enabled=false");
    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push<u8>(false);
}

void IGeneralService::CreateRewriteRule(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const bool enabled = rp.Pop<u8>() != 0;
    const auto rule_size = ctx.GetReadBufferSize();

    LOG_WARNING(Service_NIFM,
                "Rejected unsupported NIFM rewrite-rule creation, enabled={}, rule_size={}",
                enabled, rule_size);
    IPC::ResponseBuilder{ctx, 2}.Push(ResultUnknown);
}

void IGeneralService::DestroyRewriteRule(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const auto rule_id = rp.Pop<u64>();

    LOG_WARNING(Service_NIFM, "Rejected unsupported NIFM rewrite-rule destruction, id={:#x}",
                rule_id);
    IPC::ResponseBuilder{ctx, 2}.Push(ResultUnknown);
}

void IGeneralService::GetScanDataV3(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};

    std::scoped_lock lk{g_scan_mtx};
    const auto& scans = g_last_scan_results;

    const std::size_t guest_bytes = ctx.GetWriteBufferSize();
    const std::size_t max_rows = guest_bytes / sizeof(AccessPointDataV3);
    const std::size_t rows_copy = std::min<std::size_t>(scans.size(), max_rows);

    std::vector<AccessPointDataV3> rows;
    rows.resize(rows_copy);

    auto to_bars = [](u8 q) {
        return static_cast<u8>((q + 16) / 33); // quick maths
    };

    for (std::size_t i = 0; i < rows_copy; ++i) {
        const Network::ScanData& s = scans[i];
        auto& ap = rows[i];

        ap.ssid_len = s.ssid_len;
        std::memcpy(ap.ssid, s.ssid, s.ssid_len);
        ap.strength = to_bars(s.quality);
        ap.visible = 1;
        ap.has_password = (s.flags & 2) ? 2 : 1;
        ap.is_available = 1;
    }

    if (rows_copy)
        ctx.WriteBuffer(rows.data(), rows_copy * sizeof(AccessPointDataV3));

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push(static_cast<u32>(scans.size()));
}

void IGeneralService::GetCurrentIpAddress(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "called");

    auto ipv4 = Network::GetHostIPv4Address();
    if (!ipv4) {
        LOG_ERROR(Service_NIFM, "Couldn't get host IPv4 address, defaulting to 0.0.0.0");
        ipv4.emplace(Network::IPv4Address{0, 0, 0, 0});
    }

    if (auto room_member = Network::GetRoomMember().lock()) {
        if (room_member->IsConnected()) {
            ipv4 = room_member->GetFakeIpAddress();
        }
    }

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.PushRaw(*ipv4);
}

void IGeneralService::CreateTemporaryNetworkProfile(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "called");

    // The uuid sits at offset 8 in the request buffer; a short buffer would read
    // out of bounds and leak past-the-end bytes back to the guest.
    constexpr std::size_t uuid_offset = 8;
    if (!ctx.CanReadBuffer(0) || ctx.GetReadBufferSize() < uuid_offset + sizeof(u128)) {
        IPC::ResponseBuilder{ctx, 2}.Push(ResultInvalidInput);
        return;
    }

    u128 uuid{};
    const auto buffer = ctx.ReadBuffer(0);
    std::memcpy(&uuid, buffer.data() + uuid_offset, sizeof(u128));

    IPC::ResponseBuilder rb{ctx, 6, 0, 1};

    rb.Push(ResultSuccess);
    rb.PushIpcInterface<INetworkProfile>(ctx, system);
    rb.PushRaw<u128>(uuid);
}

void IGeneralService::GetCurrentIpConfigInfo(HLERequestContext& ctx) {
    Network::RefreshFromHost();
    const auto& st = Network::EmuNetState::Get();

    struct IpConfigInfo {
        IpAddressSetting ip{};
        DnsSetting dns{};
    };
    static_assert(sizeof(IpConfigInfo) == sizeof(IpAddressSetting) + sizeof(DnsSetting));

    IpConfigInfo info{};

    if (st.connected) {
        info.ip.is_automatic = true;
        info.ip.ip_address = st.ip;
        info.ip.subnet_mask = st.mask;
        info.ip.default_gateway = st.gw;

        info.dns.is_automatic = true;
        info.dns.primary_dns = {1, 1, 1, 1};
        info.dns.secondary_dns = {8, 8, 8, 8};
    }

    if (auto room_member = Network::GetRoomMember().lock()) {
        if (room_member->IsConnected()) {
            info.ip.ip_address = room_member->GetFakeIpAddress();
        }
        info.dns.is_automatic = true;
        info.dns.primary_dns = {1, 1, 1, 1};
        info.dns.secondary_dns = {8, 8, 8, 8};
    }

    IPC::ResponseBuilder rb{ctx, 2 + (sizeof(IpConfigInfo) + 3) / sizeof(u32)};
    rb.Push(ResultSuccess);
    rb.PushRaw(info);
}

void IGeneralService::SetWirelessCommunicationEnabled(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const u8 enable = rp.Pop<u8>();

    Settings::values.airplane_mode.SetValue(enable == 0 || Eden::Encore::kGuestNetworkOffline);

    IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
}

void IGeneralService::IsWirelessCommunicationEnabled(HLERequestContext& ctx) {
    const bool en = !Eden::Encore::kGuestNetworkOffline && !Settings::values.airplane_mode.GetValue();
    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push<u8>(en);
}

void IGeneralService::GetInternetConnectionStatus(HLERequestContext& ctx) {

    Network::RefreshFromHost();

    const auto& st = Network::EmuNetState::Get();
    struct Output {
        u8 type; // 1 Wi-Fi, 2 Ethernet
        u8 bars; // 0-3
        InternetConnectionStatus state;
    };
    Output out{};

    if (Eden::Encore::kGuestNetworkOffline || !st.connected) {
        out.type = 1;
        out.bars = 0;
        out.state = InternetConnectionStatus::ConnectingUnknown1;
    } else {
        out.type = st.via_wifi ? 1 : 2;
        out.bars = st.bars;
        out.state = InternetConnectionStatus::Connected;
    }

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.PushRaw(out);
}

void IGeneralService::SetEthernetCommunicationEnabled(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const u8 enable = rp.Pop<u8>();

    Network::EmuNetState::Get().ethernet_enabled.store(enable != 0);

    IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
}

void IGeneralService::IsEthernetCommunicationEnabled(HLERequestContext& ctx) {
    const bool enabled =
        !Eden::Encore::kGuestNetworkOffline &&
        Network::EmuNetState::Get().ethernet_enabled.load(std::memory_order_relaxed);

    LOG_DEBUG(Service_NIFM, "called, enabled={}", enabled);

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push<u8>(enabled);
}

void IGeneralService::NotifyConnectionStateChanged(HLERequestContext& ctx) {
    // Encore does not maintain a separate NIFM connection-state cache. All
    // public network queries refresh or read the live EmuNetState instead, so
    // there is no stale daemon state to invalidate here.
    LOG_DEBUG(Service_NIFM, "called; live network state requires no explicit invalidation");
    IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
}

void IGeneralService::SetWowlDelayedWakeTime(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const auto value = rp.Pop<s32>();
    wowl_delayed_wake_time.store(value, std::memory_order_relaxed);

    // Preserve the Horizon-visible configuration value even though Encore has
    // no wake-on-wireless power daemon on the PS5 host.
    LOG_DEBUG(Service_NIFM, "wowl_delayed_wake_time={}", value);
    IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
}

void IGeneralService::IsWiredConnectionAvailable(HLERequestContext& ctx) {
    Network::RefreshFromHost();
    const auto& st = Network::EmuNetState::Get();

    const bool available =
        !Eden::Encore::kGuestNetworkOffline && st.connected && !st.via_wifi &&
        st.ethernet_enabled.load(std::memory_order_relaxed);

    LOG_DEBUG(Service_NIFM, "called, available={}", available);

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push<u8>(available);
}

void IGeneralService::IsAnyInternetRequestAccepted(HLERequestContext& ctx) {
    const auto buffer = ctx.ReadBuffer();
    if (buffer.size() < sizeof(u32)) {
        LOG_ERROR(Service_NIFM, "ClientId input buffer too small: {}", buffer.size());
        IPC::ResponseBuilder{ctx, 2}.Push(ResultInvalidInput);
        return;
    }

    u32 requested_client_id{};
    std::memcpy(&requested_client_id, buffer.data(), sizeof(requested_client_id));
    const bool is_accepted = HasAcceptedRequestForClient(requested_client_id);

    LOG_DEBUG(Service_NIFM, "called, client_id={}, is_accepted={}", requested_client_id,
              is_accepted);

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push<u8>(is_accepted);
}

void IGeneralService::IsAnyForegroundRequestAccepted(HLERequestContext& ctx) {
    const bool is_accepted =
        g_accepted_foreground_requests.load(std::memory_order_relaxed) != 0;

    LOG_DEBUG(Service_NIFM, "called, is_accepted={}", is_accepted);

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push<u8>(is_accepted);
}

void IGeneralService::PutToSleep(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "called; Encore has no separate NIFM daemon power state");
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void IGeneralService::WakeUp(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "called; Encore has no separate NIFM daemon power state");
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void IGeneralService::GetSsidListVersion(HLERequestContext& ctx) {
    // Encore does not maintain Horizon's persistent SSID list. Version zero represents
    // the intentionally empty local list and is stable for the lifetime of the service.
    constexpr u32 ssid_list_version = 0;
    LOG_DEBUG(Service_NIFM, "called, local_ssid_list_version={}", ssid_list_version);

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push(ssid_list_version);
}


void IGeneralService::SetExclusiveClient(HLERequestContext& ctx) {
    const auto buffer = ctx.ReadBuffer();
    if (buffer.size() < sizeof(u32)) {
        LOG_ERROR(Service_NIFM, "ClientId input buffer too small: {}", buffer.size());
        IPC::ResponseBuilder{ctx, 2}.Push(ResultInvalidInput);
        return;
    }

    u32 requested_client_id{};
    std::memcpy(&requested_client_id, buffer.data(), sizeof(requested_client_id));
    exclusive_client_id.store(requested_client_id, std::memory_order_relaxed);

    LOG_DEBUG(Service_NIFM, "called, client_id={}", requested_client_id);
    IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
}

void IGeneralService::Shutdown(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "called; no separate NIFM daemon is owned by Encore");
    IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
}

void IGeneralService::GetTelemetorySystemEventReadableHandle(HLERequestContext& ctx) {
    LOG_WARNING(Service_NIFM,
                "Rejected NIFM telemetry event request: Encore has no telemetry producer");
    IPC::ResponseBuilder{ctx, 2}.Push(ResultUnknown);
}

void IGeneralService::GetTelemetryInfo(HLERequestContext& ctx) {
    LOG_WARNING(Service_NIFM,
                "Rejected NIFM telemetry info request: telemetry payload is not modeled");
    IPC::ResponseBuilder{ctx, 2}.Push(ResultUnknown);
}

void IGeneralService::GetAllowedChannels(HLERequestContext& ctx) {
    LOG_WARNING(Service_NIFM,
                "Rejected NIFM allowed-channel query: host scanner exposes no regulatory channel set");
    IPC::ResponseBuilder{ctx, 2}.Push(ResultUnknown);
}

void IGeneralService::NotifyApplicationSuspended(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const auto process_id = rp.Pop<u64>();
    LOG_WARNING(Service_NIFM,
                "Rejected NIFM application-suspended notification for pid={:#x}: "
                "no per-application NIFM suspend backend",
                process_id);
    IPC::ResponseBuilder{ctx, 2}.Push(ResultUnknown);
}

void IGeneralService::SetAcceptableNetworkTypeFlag(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const auto flag = rp.Pop<u32>();
    acceptable_network_type_flag.store(flag, std::memory_order_relaxed);

    LOG_DEBUG(Service_NIFM, "called, flag={:#x}", flag);
    IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
}

void IGeneralService::GetAcceptableNetworkTypeFlag(HLERequestContext& ctx) {
    const auto flag = acceptable_network_type_flag.load(std::memory_order_relaxed);

    LOG_DEBUG(Service_NIFM, "called, flag={:#x}", flag);
    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push(flag);
}

void IGeneralService::GetDefaultIpSetting(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "called");

    if (ctx.GetWriteBufferSize() < sizeof(IpSettingData)) {
        LOG_ERROR(Service_NIFM, "Default IP output buffer too small: {}", ctx.GetWriteBufferSize());
        IPC::ResponseBuilder{ctx, 2}.Push(ResultInvalidInput);
        return;
    }

    IpSettingData setting{};
    bool have_saved_setting = false;
    {
        std::scoped_lock lk{g_default_ip_setting_mtx};
        if (g_default_ip_setting.has_value()) {
            setting = *g_default_ip_setting;
            have_saved_setting = true;
        }
    }

    if (!have_saved_setting) {
        Network::RefreshFromHost();
        const auto& st = Network::EmuNetState::Get();

        setting.ip_address_setting.is_automatic = true;
        setting.dns_setting.is_automatic = true;
        setting.proxy_setting.is_enabled = false;
        setting.mtu = 1500;

        if (st.connected) {
            setting.ip_address_setting.ip_address = st.ip;
            setting.ip_address_setting.subnet_mask = st.mask;
            setting.ip_address_setting.default_gateway = st.gw;
            setting.dns_setting.primary_dns = {1, 1, 1, 1};
            setting.dns_setting.secondary_dns = {8, 8, 8, 8};
        }

        if (auto room_member = Network::GetRoomMember().lock();
            room_member && room_member->IsConnected()) {
            setting.ip_address_setting.ip_address = room_member->GetFakeIpAddress();
        }

        std::scoped_lock lk{g_default_ip_setting_mtx};
        if (!g_default_ip_setting.has_value()) {
            g_default_ip_setting = setting;
        } else {
            setting = *g_default_ip_setting;
        }
    }

    ctx.WriteBuffer(setting);
    IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
}

void IGeneralService::SetDefaultIpSetting(HLERequestContext& ctx) {
    LOG_DEBUG(Service_NIFM, "called");

    if (!ctx.CanReadBuffer(0) || ctx.GetReadBufferSize() < sizeof(IpSettingData)) {
        LOG_ERROR(Service_NIFM, "Default IP input buffer too small: {}", ctx.GetReadBufferSize());
        IPC::ResponseBuilder{ctx, 2}.Push(ResultInvalidInput);
        return;
    }

    const auto data = ctx.ReadBufferCopy(0);
    IpSettingData setting{};
    std::memcpy(&setting, data.data(), sizeof(setting));

    {
        std::scoped_lock lk{g_default_ip_setting_mtx};
        g_default_ip_setting = setting;
    }

    IPC::ResponseBuilder{ctx, 2}.Push(ResultSuccess);
}

void IGeneralService::ConfirmSystemAvailability(HLERequestContext& ctx) {
    // The service object itself is Encore's availability boundary. There is no separate
    // Nintendo NIFM system daemon to confirm after this interface has been created.
    LOG_DEBUG(Service_NIFM, "called; NIFM service is locally available");

    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void IGeneralService::SetBackgroundRequestEnabled(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const bool enabled = rp.Pop<bool>();

    // Requests are evaluated synchronously by Encore; no autonomous NIFM background daemon
    // exists whose scheduling could be enabled or disabled.
    LOG_DEBUG(Service_NIFM, "called, enabled={} (no separate background daemon)", enabled);

    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void IGeneralService::GetCurrentAccessPointOld(HLERequestContext& ctx) {
    Network::RefreshFromHost();

    const auto& st = Network::EmuNetState::Get();
    AccessPointDataOld access_point_info{};

    if (st.connected && st.via_wifi) {
        access_point_info.ssid_len =
            static_cast<u8>(std::min<std::size_t>(std::strlen(st.ssid),
                                                  sizeof(access_point_info.ssid)));
        access_point_info.strength = st.bars;
        access_point_info.is_connectable = 1;
        access_point_info.is_available = 1;
        std::memcpy(access_point_info.ssid, st.ssid, access_point_info.ssid_len);
    }

    ctx.WriteBuffer(access_point_info);

    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void IGeneralService::GetCurrentAccessPoint(HLERequestContext& ctx) {
    Network::RefreshFromHost();

    const auto& st = Network::EmuNetState::Get();

    AccessPointDataV3 access_point_info{};

    if (st.connected && st.via_wifi) {
        access_point_info.ssid_len = static_cast<u8>(std::strlen(st.ssid));
        access_point_info.strength = st.bars;
        access_point_info.visible = 1;
        access_point_info.is_available = 1;
        std::memcpy(access_point_info.ssid, st.ssid, access_point_info.ssid_len);
    }

    ctx.WriteBuffer(access_point_info);

    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

IGeneralService::IGeneralService(Core::System& system_)
    : ServiceFramework{system_, "IGeneralService"},
      client_id{g_next_client_id.fetch_add(1, std::memory_order_relaxed)} {
    if (client_id == 0) {
        client_id = g_next_client_id.fetch_add(1, std::memory_order_relaxed);
    }
    // clang-format off

    static const FunctionInfo functions[] = {
        {1, &IGeneralService::GetClientId, "GetClientId"},
        {2, &IGeneralService::CreateScanRequest, "CreateScanRequest"},
        {4, &IGeneralService::CreateRequest, "CreateRequest"},
        {5, &IGeneralService::GetCurrentNetworkProfile, "GetCurrentNetworkProfile"},
        {6, &IGeneralService::EnumerateNetworkInterfaces, "EnumerateNetworkInterfaces"},
        {7, &IGeneralService::EnumerateNetworkProfiles, "EnumerateNetworkProfiles"},
        {8, &IGeneralService::GetNetworkProfile, "GetNetworkProfile"},
        {9, &IGeneralService::SetNetworkProfile, "SetNetworkProfile"},
        {10, &IGeneralService::RemoveNetworkProfile, "RemoveNetworkProfile"},
        {11, &IGeneralService::GetScanData, "GetScanDataOld"},
        {12, &IGeneralService::GetCurrentIpAddress, "GetCurrentIpAddress"},
        {13, &IGeneralService::GetCurrentAccessPointOld, "GetCurrentAccessPointOld"},
        {14, &IGeneralService::CreateTemporaryNetworkProfile, "CreateTemporaryNetworkProfile"},
        {15, &IGeneralService::GetCurrentIpConfigInfo, "GetCurrentIpConfigInfo"},
        {16, &IGeneralService::SetWirelessCommunicationEnabled, "SetWirelessCommunicationEnabled"},
        {17, &IGeneralService::IsWirelessCommunicationEnabled, "IsWirelessCommunicationEnabled"},
        {18, &IGeneralService::GetInternetConnectionStatus, "GetInternetConnectionStatus"},
        {19, &IGeneralService::SetEthernetCommunicationEnabled, "SetEthernetCommunicationEnabled"},
        {20, &IGeneralService::IsEthernetCommunicationEnabled, "IsEthernetCommunicationEnabled"},
        {21, &IGeneralService::IsAnyInternetRequestAccepted, "IsAnyInternetRequestAccepted"},
        {22, &IGeneralService::IsAnyForegroundRequestAccepted, "IsAnyForegroundRequestAccepted"},
        {23, &IGeneralService::PutToSleep, "PutToSleep"},
        {24, &IGeneralService::WakeUp, "WakeUp"},
        {25, &IGeneralService::GetSsidListVersion, "GetSsidListVersion"},
        {26, &IGeneralService::SetExclusiveClient, "SetExclusiveClient"},
        {27, &IGeneralService::GetDefaultIpSetting, "GetDefaultIpSetting"},
        {28, &IGeneralService::SetDefaultIpSetting, "SetDefaultIpSetting"},
        {29, &IGeneralService::SetWirelessCommunicationEnabled, "SetWirelessCommunicationEnabledForTest"},
        {30, &IGeneralService::SetEthernetCommunicationEnabled, "SetEthernetCommunicationEnabledForTest"},
        {31, &IGeneralService::GetTelemetorySystemEventReadableHandle,
         "GetTelemetorySystemEventReadableHandle"},
        {32, &IGeneralService::GetTelemetryInfo, "GetTelemetryInfo"},
        {33, &IGeneralService::ConfirmSystemAvailability, "ConfirmSystemAvailability"}, // 2.0.0+
        {34, &IGeneralService::SetBackgroundRequestEnabled, "SetBackgroundRequestEnabled"}, // 4.0.0+
        {35, &IGeneralService::GetScanDataV2, "GetScanData"},
        {36, &IGeneralService::GetCurrentAccessPoint, "GetCurrentAccessPoint"},
        {37, &IGeneralService::Shutdown, "Shutdown"},
        {38, &IGeneralService::GetAllowedChannels, "GetAllowedChannels"},
        {39, &IGeneralService::NotifyApplicationSuspended, "NotifyApplicationSuspended"},
        {40, &IGeneralService::SetAcceptableNetworkTypeFlag, "SetAcceptableNetworkTypeFlag"},
        {41, &IGeneralService::GetAcceptableNetworkTypeFlag, "GetAcceptableNetworkTypeFlag"},
        {42, &IGeneralService::NotifyConnectionStateChanged, "NotifyConnectionStateChanged"},
        {43, &IGeneralService::SetWowlDelayedWakeTime, "SetWowlDelayedWakeTime"},
        {44, &IGeneralService::IsWiredConnectionAvailable, "IsWiredConnectionAvailable"}, // 18.0.0+
        {45, &IGeneralService::IsNetworkEmulationFeatureEnabled,
         "IsNetworkEmulationFeatureEnabled"}, // 18.0.0+
        {46, &IGeneralService::SelectActiveNetworkEmulationProfileIdForDebug,
         "SelectActiveNetworkEmulationProfileIdForDebug"}, // 18.0.0+
        {47, &IGeneralService::GetScanDataV3, "GetScanData"}, // 19.0.0+
        {50, &IGeneralService::IsRewriteFeatureEnabled, "IsRewriteFeatureEnabled"}, // 18.0.0+
        {51, &IGeneralService::CreateRewriteRule, "CreateRewriteRule"}, // 18.0.0+
        {52, &IGeneralService::DestroyRewriteRule, "DestroyRewriteRule"}, // 18.0.0+
        {101, &IGeneralService::StubReplyZeroed, "Unknown101"},
    };
    // clang-format on

    RegisterHandlers(functions);
}

IGeneralService::~IGeneralService() = default;

class NetworkInterface final : public ServiceFramework<NetworkInterface> {
public:
    explicit NetworkInterface(const char* name, Core::System& system_)
        : ServiceFramework{system_, name} {
        static const FunctionInfo functions[] = {
            {4, &NetworkInterface::CreateGeneralServiceOld, "CreateGeneralServiceOld"},
            {5, &NetworkInterface::CreateGeneralService, "CreateGeneralService"},
        };
        RegisterHandlers(functions);
    }

private:
    void CreateGeneralServiceOld(HLERequestContext& ctx) {
        LOG_DEBUG(Service_NIFM, "called");

        IPC::ResponseBuilder rb{ctx, 2, 0, 1};
        rb.Push(ResultSuccess);
        rb.PushIpcInterface<IGeneralService>(ctx, system);
    }

    void CreateGeneralService(HLERequestContext& ctx) {
        LOG_DEBUG(Service_NIFM, "called");

        IPC::ResponseBuilder rb{ctx, 2, 0, 1};
        rb.Push(ResultSuccess);
        rb.PushIpcInterface<IGeneralService>(ctx, system);
    }
};

void LoopProcess(Core::System& system) {
    auto server_manager = std::make_unique<ServerManager>(system);

    server_manager->RegisterNamedService("nifm:a", std::make_shared<NetworkInterface>("nifm:a", system), 2);
    server_manager->RegisterNamedService("nifm:s", std::make_shared<NetworkInterface>("nifm:s", system), 16);
    server_manager->RegisterNamedService("nifm:u", std::make_shared<NetworkInterface>("nifm:u", system), 5);
    ServerManager::RunServer(std::move(server_manager));
}

} // namespace Service::NIFM
