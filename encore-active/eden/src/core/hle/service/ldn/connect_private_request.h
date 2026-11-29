// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <array>
#include <cstddef>
#include "core/hle/service/ldn/ldn_types.h"

namespace Service::LDN {
// Command 303 uses libnx's declaration-order input struct. The wire
// SecurityParameter is byte-aligned; the native SessionId contains u64s.
struct ConnectPrivateRequest {
    SecurityConfig security_config;
    std::array<u8, sizeof(SecurityParameter)> security_parameter;
    UserConfig user_config;
    s32 local_communication_version;
    ConnectOption option;
    u32 pad;
    NetworkConfig network_config;
};
static_assert(offsetof(ConnectPrivateRequest, security_parameter) == 0x44);
static_assert(offsetof(ConnectPrivateRequest, user_config) == 0x64);
static_assert(offsetof(ConnectPrivateRequest, local_communication_version) == 0x94);
static_assert(offsetof(ConnectPrivateRequest, option) == 0x98);
static_assert(offsetof(ConnectPrivateRequest, network_config) == 0xa0);
static_assert(sizeof(ConnectPrivateRequest) == 0xc0);
} // namespace Service::LDN
