#include "network_audit.h"
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <string_view>
#include <utility>
#include <vector>

#include "common/string_util.h"
#include "common/swap.h"
#include "core/core.h"
#include "core/hle/service/ipc_helpers.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/service/sockets/sfdnsres.h"
#include "core/hle/service/sockets/encore_guest_network_policy.h"
#include "network_domain_rules.h"
#include "core/hle/service/sockets/sockets.h"
#include "core/hle/service/sockets/sockets_translate.h"
#include "core/internal_network/network.h"
#include "core/memory.h"

namespace Service::Sockets {

namespace {
std::atomic<u64> guest_dns_sequence{0};

void LogGuestDnsEvent(std::string_view kind, const std::string& host, HLERequestContext& ctx) {
    const u64 sequence = guest_dns_sequence.fetch_add(1, std::memory_order_relaxed) + 1;
    if (sequence > 64 && (sequence & (sequence - 1)) != 0) {
        return;
    }
    auto& thread = ctx.GetThread();
    const auto& context = thread.GetContext();
    const u64 stack_top = thread.GetUserStackTop().GetValue();
    const u64 sp_from_top = stack_top >= context.sp ? stack_top - context.sp : 0;
    LOG_WARNING(Service,
                "EDEN_GUEST_DNS seq={} kind={} host={} tid={} pc={:#x} lr={:#x} sp={:#x} "
                "fp={:#x} stack_top={:#x} sp_from_top={:#x}",
                sequence, kind, host.substr(0, 96), thread.GetThreadId(), context.pc, context.lr,
                context.sp, context.fp, stack_top, sp_from_top);
}
} // namespace

SFDNSRES::SFDNSRES(Core::System& system_) : ServiceFramework{system_, "sfdnsres"} {
    static const FunctionInfo functions[] = {
        {0, &SFDNSRES::RejectUnsupportedResolverExtension, "SetDnsAddressesPrivateRequest"},
        {1, &SFDNSRES::RejectUnsupportedResolverExtension, "GetDnsAddressPrivateRequest"},
        {2, &SFDNSRES::GetHostByNameRequest, "GetHostByNameRequest"},
        {3, &SFDNSRES::RejectUnsupportedResolverExtension, "GetHostByAddrRequest"},
        {4, &SFDNSRES::GetHostStringErrorRequest, "GetHostStringErrorRequest"},
        {5, &SFDNSRES::GetGaiStringErrorRequest, "GetGaiStringErrorRequest"},
        {6, &SFDNSRES::GetAddrInfoRequest, "GetAddrInfoRequest"},
        {7, &SFDNSRES::RejectUnsupportedResolverExtension, "GetNameInfoRequest"},
        {8, &SFDNSRES::RequestCancelHandleRequest, "RequestCancelHandleRequest"},
        {9, &SFDNSRES::CancelRequest, "CancelRequest"},
        {10, &SFDNSRES::GetHostByNameRequestWithOptions, "GetHostByNameRequestWithOptions"},
        {11, &SFDNSRES::RejectUnsupportedResolverExtension, "GetHostByAddrRequestWithOptions"},
        {12, &SFDNSRES::GetAddrInfoRequestWithOptions, "GetAddrInfoRequestWithOptions"},
        {13, &SFDNSRES::RejectUnsupportedResolverExtension, "GetNameInfoRequestWithOptions"},
        {14, &SFDNSRES::ResolverSetOptionRequest, "ResolverSetOptionRequest"},
        {15, &SFDNSRES::RejectUnsupportedResolverExtension, "ResolverGetOptionRequest"},
    };
    RegisterHandlers(functions);
}

void SFDNSRES::RejectUnsupportedResolverExtension(HLERequestContext& ctx) {
    // Keep forward host/name resolution functional. Reverse lookup, private DNS
    // configuration and opaque resolver options are not modeled by Encore.
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(IPC::ResultNotSupported);
}

SFDNSRES::~SFDNSRES() = default;

enum class NetDbError : s32 {
    Internal = -1,
    Success = 0,
    HostNotFound = 1,
    TryAgain = 2,
    NoRecovery = 3,
    NoData = 4,
};

static NetDbError GetAddrInfoErrorToNetDbError(GetAddrInfoError result) {
    // These combinations have been verified on console (but are not
    // exhaustive).
    switch (result) {
    case GetAddrInfoError::SUCCESS:
        return NetDbError::Success;
    case GetAddrInfoError::AGAIN:
        return NetDbError::TryAgain;
    case GetAddrInfoError::NODATA:
        return NetDbError::HostNotFound;
    case GetAddrInfoError::SERVICE:
        return NetDbError::Success;
    default:
        return NetDbError::HostNotFound;
    }
}

static Errno GetAddrInfoErrorToErrno(GetAddrInfoError result) {
    // These combinations have been verified on console (but are not
    // exhaustive).
    switch (result) {
    case GetAddrInfoError::SUCCESS:
        // Note: Sometimes a successful lookup sets errno to EADDRNOTAVAIL for
        // some reason, but that doesn't seem useful to implement.
        return Errno::SUCCESS;
    case GetAddrInfoError::AGAIN:
        return Errno::SUCCESS;
    case GetAddrInfoError::NODATA:
        return Errno::SUCCESS;
    case GetAddrInfoError::SERVICE:
        return Errno::INVAL;
    default:
        return Errno::SUCCESS;
    }
}

template <typename T>
static void Append(std::vector<u8>& vec, T t) {
    const size_t offset = vec.size();
    vec.resize(offset + sizeof(T));
    std::memcpy(vec.data() + offset, &t, sizeof(T));
}

static void AppendNulTerminated(std::vector<u8>& vec, std::string_view str) {
    const size_t offset = vec.size();
    vec.resize(offset + str.size() + 1);
    std::memmove(vec.data() + offset, str.data(), str.size());
}

// We implement gethostbyname using the host's getaddrinfo rather than the
// host's gethostbyname, because it simplifies portability: e.g., getaddrinfo
// behaves the same on Unix and Windows, unlike gethostbyname where Windows
// doesn't implement h_errno.
static std::vector<u8> SerializeAddrInfoAsHostEnt(const std::vector<Network::AddrInfo>& vec,
                                                  std::string_view host) {

    std::vector<u8> data;
    // h_name: use the input hostname (append nul-terminated)
    AppendNulTerminated(data, host);
    // h_aliases: leave empty

    Append<u32_be>(data, 0); // count of h_aliases
    // (If the count were nonzero, the aliases would be appended as nul-terminated here.)
    Append<u16_be>(data, static_cast<u16>(Domain::INET)); // h_addrtype
    Append<u16_be>(data, sizeof(Network::IPv4Address));   // h_length
    // h_addr_list:
    size_t count = vec.size();
    ASSERT(count <= UINT32_MAX);
    Append<u32_be>(data, static_cast<uint32_t>(count));
    for (const Network::AddrInfo& addrinfo : vec) {
        // On the Switch, this is passed through htonl despite already being
        // big-endian, so it ends up as little-endian.
        Append<u32_le>(data, Network::IPv4AddressToInteger(addrinfo.addr.ip));

        LOG_INFO(Service, "Resolved host '{}' to IPv4 address {}", host,
                 Network::IPv4AddressToString(addrinfo.addr.ip));
    }
    return data;
}

static std::pair<u32, GetAddrInfoError> GetHostByNameRequestImpl(HLERequestContext& ctx) {
    struct InputParameters {
        u8 use_nsd_resolve;
        u32 cancel_handle;
        u64 process_id;
    };
    static_assert(sizeof(InputParameters) == 0x10);

    IPC::RequestParser rp{ctx};
    const auto parameters = rp.PopRaw<InputParameters>();

    LOG_WARNING(
        Service,
        "called with ignored parameters: use_nsd_resolve={}, cancel_handle={}, process_id={}",
        parameters.use_nsd_resolve, parameters.cancel_handle, parameters.process_id);

    const auto host_buffer = ctx.ReadBuffer(0);
    const std::string host = Common::StringFromBuffer(host_buffer);
    // For now, ignore options, which are in input buffer 1 for GetHostByNameRequestWithOptions.

    // No host DNS for emulated titles, regardless of destination. The
    // launcher artwork uses Common::Net::MakeRequest, not this guest IPC.
    if (Eden::Encore::kGuestNetworkOffline) LogGuestDnsEvent("offline", host, ctx);
    if (Eden::Encore::kGuestNetworkOffline) return {0, GetAddrInfoError::NODATA};
    const bool encore_denied = eden_network_host_blocked(host.c_str()) != 0;
    eden_network_audit_event("guest", encore_denied ? "dns-denied" : "dns-allowed", host.c_str(), 0, encore_denied ? 1 : 0);
    if (encore_denied) LogGuestDnsEvent("blocked", host, ctx);
    if (encore_denied) return {0, GetAddrInfoError::AGAIN};

    auto res_v = Network::GetAddressInfo(host, /*service*/ std::nullopt);
    if (eden_network_audit_active()) {
        const bool found = std::get_if<std::vector<Network::AddrInfo>>(&res_v) != nullptr;
        eden_network_audit_event("guest", found ? "dns-resolved" : "dns-error", host.c_str(), 0, found ? 0 : 1);
    }
    if (auto* res = std::get_if<std::vector<Network::AddrInfo>>(&res_v)) {
        const std::vector<u8> data = SerializeAddrInfoAsHostEnt(*res, host);
        const u32 data_size = u32(data.size());
        ctx.WriteBuffer(data, 0);
        LogGuestDnsEvent("resolved", host, ctx);
        return {data_size, GetAddrInfoError::SUCCESS};
    }
    auto* err = std::get_if<Network::GetAddrInfoError>(&res_v);
    LogGuestDnsEvent("error", host, ctx);
    return {0, Translate(*err)};
}

void SFDNSRES::GetHostByNameRequest(HLERequestContext& ctx) {
    auto [data_size, emu_gai_err] = GetHostByNameRequestImpl(ctx);

    struct OutputParameters {
        NetDbError netdb_error;
        Errno bsd_errno;
        u32 data_size;
    };
    static_assert(sizeof(OutputParameters) == 0xc);

    IPC::ResponseBuilder rb{ctx, 5};
    rb.Push(ResultSuccess);
    rb.PushRaw(OutputParameters{
        .netdb_error = GetAddrInfoErrorToNetDbError(emu_gai_err),
        .bsd_errno = GetAddrInfoErrorToErrno(emu_gai_err),
        .data_size = data_size,
    });
}

void SFDNSRES::GetHostByNameRequestWithOptions(HLERequestContext& ctx) {
    auto [data_size, emu_gai_err] = GetHostByNameRequestImpl(ctx);

    struct OutputParameters {
        u32 data_size;
        NetDbError netdb_error;
        Errno bsd_errno;
    };
    static_assert(sizeof(OutputParameters) == 0xc);

    IPC::ResponseBuilder rb{ctx, 5};
    rb.Push(ResultSuccess);
    rb.PushRaw(OutputParameters{
        .data_size = data_size,
        .netdb_error = GetAddrInfoErrorToNetDbError(emu_gai_err),
        .bsd_errno = GetAddrInfoErrorToErrno(emu_gai_err),
    });
}

static std::vector<u8> SerializeAddrInfo(const std::vector<Network::AddrInfo>& vec,
                                         std::string_view host) {
    // Adapted from
    // https://github.com/switchbrew/libnx/blob/c5a9a909a91657a9818a3b7e18c9b91ff0cbb6e3/nx/source/runtime/resolver.c#L190
    std::vector<u8> data;

    for (const Network::AddrInfo& addrinfo : vec) {
        // serialized addrinfo:
        Append<u32_be>(data, 0xBEEFCAFE);                                        // magic
        Append<u32_be>(data, 0);                                                 // ai_flags
        Append<u32_be>(data, static_cast<u32>(Translate(addrinfo.family)));      // ai_family
        Append<u32_be>(data, static_cast<u32>(Translate(addrinfo.socket_type))); // ai_socktype
        Append<u32_be>(data, static_cast<u32>(Translate(addrinfo.protocol)));    // ai_protocol
        Append<u32_be>(data, 16); // ai_addrlen
        // ^ *not* sizeof(SerializedSockAddrIn), not that it matters since they're the same size

        // ai_addr:
        Append<u16_be>(data, static_cast<u16>(Translate(addrinfo.addr.family))); // sin_family
        // On the Switch, the following fields are passed through htonl despite
        // already being big-endian, so they end up as little-endian.
        Append<u16_le>(data, addrinfo.addr.portno);                            // sin_port
        Append<u32_le>(data, Network::IPv4AddressToInteger(addrinfo.addr.ip)); // sin_addr
        data.resize(data.size() + 8, 0);                                       // sin_zero

        if (addrinfo.canon_name.has_value()) {
            AppendNulTerminated(data, *addrinfo.canon_name);
        } else {
            data.push_back(0);
        }

        LOG_INFO(Service, "Resolved host '{}' to IPv4 address {}", host,
                 Network::IPv4AddressToString(addrinfo.addr.ip));
    }

    data.resize(data.size() + 4, 0); // 4-byte sentinel value

    return data;
}

static std::pair<u32, GetAddrInfoError> GetAddrInfoRequestImpl(HLERequestContext& ctx) {
    struct InputParameters {
        u8 use_nsd_resolve;
        u32 cancel_handle;
        u64 process_id;
    };
    static_assert(sizeof(InputParameters) == 0x10);

    IPC::RequestParser rp{ctx};
    const auto parameters = rp.PopRaw<InputParameters>();

    LOG_WARNING(
        Service,
        "called with ignored parameters: use_nsd_resolve={}, cancel_handle={}, process_id={}",
        parameters.use_nsd_resolve, parameters.cancel_handle, parameters.process_id);

    // TODO: If use_nsd_resolve is true, pass the name through NSD::Resolve
    // before looking up.

    const auto host_buffer = ctx.ReadBuffer(0);
    const std::string host = Common::StringFromBuffer(host_buffer);

    // No host DNS for emulated titles, regardless of destination. The
    // launcher artwork uses Common::Net::MakeRequest, not this guest IPC.
    if (Eden::Encore::kGuestNetworkOffline) LogGuestDnsEvent("offline", host, ctx);
    if (Eden::Encore::kGuestNetworkOffline) return {0, GetAddrInfoError::NODATA};
    const bool encore_denied = eden_network_host_blocked(host.c_str()) != 0;
    eden_network_audit_event("guest", encore_denied ? "dns-denied" : "dns-allowed", host.c_str(), 0, encore_denied ? 1 : 0);
    if (encore_denied) LogGuestDnsEvent("blocked", host, ctx);
    if (encore_denied) return {0, GetAddrInfoError::AGAIN};

    std::optional<std::string> service = std::nullopt;
    if (ctx.CanReadBuffer(1)) {
        const std::span<const u8> service_buffer = ctx.ReadBuffer(1);
        service = Common::StringFromBuffer(service_buffer);
    }

    // Serialized hints are also passed in a buffer, but are ignored for now.

    auto res_v = Network::GetAddressInfo(host, service);
    if (eden_network_audit_active()) {
        const bool found = std::get_if<std::vector<Network::AddrInfo>>(&res_v) != nullptr;
        eden_network_audit_event("guest", found ? "dns-resolved" : "dns-error", host.c_str(), 0, found ? 0 : 1);
    }
    if (auto* res = std::get_if<std::vector<Network::AddrInfo>>(&res_v)) {
        const std::vector<u8> data = SerializeAddrInfo(*res, host);
        const u32 data_size = u32(data.size());
        ctx.WriteBuffer(data, 0);
        LogGuestDnsEvent("resolved", host, ctx);
        return {data_size, GetAddrInfoError::SUCCESS};
    }
    auto* err = std::get_if<Network::GetAddrInfoError>(&res_v);
    LogGuestDnsEvent("error", host, ctx);
    return {0, Translate(*err)};
}

void SFDNSRES::GetAddrInfoRequest(HLERequestContext& ctx) {
    auto [data_size, emu_gai_err] = GetAddrInfoRequestImpl(ctx);

    struct OutputParameters {
        Errno bsd_errno;
        GetAddrInfoError gai_error;
        u32 data_size;
    };
    static_assert(sizeof(OutputParameters) == 0xc);

    IPC::ResponseBuilder rb{ctx, 5};
    rb.Push(ResultSuccess);
    rb.PushRaw(OutputParameters{
        .bsd_errno = GetAddrInfoErrorToErrno(emu_gai_err),
        .gai_error = emu_gai_err,
        .data_size = data_size,
    });
}

void SFDNSRES::GetHostStringErrorRequest(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const auto error = static_cast<NetDbError>(rp.Pop<u32>());

    std::string result;
    switch (error) {
    case NetDbError::Success:
        result = "Resolver success";
        break;
    case NetDbError::HostNotFound:
        result = "Host not found";
        break;
    case NetDbError::TryAgain:
        result = "Temporary resolver failure";
        break;
    case NetDbError::NoRecovery:
        result = "Non-recoverable resolver failure";
        break;
    case NetDbError::NoData:
        result = "No address associated with host";
        break;
    default:
        result = "Resolver internal error";
        break;
    }

    ctx.WriteBuffer(result);
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void SFDNSRES::RequestCancelHandleRequest(HLERequestContext& ctx) {
    // DNS work is synchronous in Encore today. Still provide unique HOS-style
    // cancel tokens so libnx can pair a later CancelRequest without failing IPC.
    static std::atomic<u32> next_cancel_handle{1};
    u32 handle = next_cancel_handle.fetch_add(1, std::memory_order_relaxed);
    if (handle == 0) {
        handle = next_cancel_handle.fetch_add(1, std::memory_order_relaxed);
    }

    IPC::ResponseBuilder rb{ctx, 3};
    rb.Push(ResultSuccess);
    rb.Push(handle);
}

void SFDNSRES::CancelRequest(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const u32 handle = rp.Pop<u32>();
    [[maybe_unused]] const u32 padding = rp.Pop<u32>();
    [[maybe_unused]] const u64 process_id = rp.Pop<u64>();
    LOG_DEBUG(Service, "cancel resolver request handle={:#x}; resolver is synchronous", handle);

    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void SFDNSRES::GetGaiStringErrorRequest(HLERequestContext& ctx) {
    struct InputParameters {
        GetAddrInfoError gai_errno;
    };
    IPC::RequestParser rp{ctx};
    auto input = rp.PopRaw<InputParameters>();

    const std::string result = Translate(input.gai_errno);
    ctx.WriteBuffer(result);

    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(ResultSuccess);
}

void SFDNSRES::GetAddrInfoRequestWithOptions(HLERequestContext& ctx) {
    // Additional options are ignored
    auto [data_size, emu_gai_err] = GetAddrInfoRequestImpl(ctx);

    struct OutputParameters {
        u32 data_size;
        GetAddrInfoError gai_error;
        NetDbError netdb_error;
        Errno bsd_errno;
    };
    static_assert(sizeof(OutputParameters) == 0x10);

    IPC::ResponseBuilder rb{ctx, 6};
    rb.Push(ResultSuccess);
    rb.PushRaw(OutputParameters{
        .data_size = data_size,
        .gai_error = emu_gai_err,
        .netdb_error = GetAddrInfoErrorToNetDbError(emu_gai_err),
        .bsd_errno = GetAddrInfoErrorToErrno(emu_gai_err),
    });
}

void SFDNSRES::ResolverSetOptionRequest(HLERequestContext& ctx) {
    IPC::RequestParser rp{ctx};
    const u64 option_id = rp.Pop<u64>();
    const auto options = ctx.ReadBuffer(0);

    // HOS accepts an opaque resolver-option buffer here. The active host resolver does not
    // implement those option semantics yet, but the IPC payload and both result words must
    // still be consumed/returned with the correct shape.
    LOG_DEBUG(Service, "called, option_id={:#x}, options_size={:#x}", option_id, options.size());

    IPC::ResponseBuilder rb{ctx, 4};
    rb.Push(ResultSuccess);
    rb.Push<s32>(0); // ret
    rb.Push<u32>(0); // bsd errno
}


DNS_PRIV::DNS_PRIV(Core::System& system_)
    : ServiceFramework{system_, "dns:priv"} {
    // clang-format off
    static const FunctionInfo functions[] = {
        {0, &DNS_PRIV::RejectUnsupportedPrivateDns, "Cmd0"},
        {1, &DNS_PRIV::RejectUnsupportedPrivateDns, "Cmd1"},
        {2, &DNS_PRIV::RejectUnsupportedPrivateDns, "Cmd2"},
    };
    // clang-format on
    RegisterHandlers(functions);
}

void DNS_PRIV::RejectUnsupportedPrivateDns(HLERequestContext& ctx) {
    IPC::ResponseBuilder rb{ctx, 2};
    rb.Push(IPC::ResultNotSupported);
}

DNS_PRIV::~DNS_PRIV() = default;


} // namespace Service::Sockets
