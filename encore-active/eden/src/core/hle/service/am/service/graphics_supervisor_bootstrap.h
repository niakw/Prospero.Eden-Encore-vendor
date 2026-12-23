// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// A pure state transition layer extracted from upstream GraphicsSupervisor
// commands 4, 11, 101, 401, 402, 497. This is NOT the full kernel-owned
// session or external guest driver; success here permits (not creates) a session.
#include <cstdint>
#include <span>
#include "core/hle/service/am/service/graphics_supervisor_protocol.h"

namespace Service::AM::GraphicsSupervisorBootstrap {
using U32=std::uint32_t;
using U64=std::uint64_t;
enum class Phase { Created, Initialized, ProcessBound, Ready };
enum class Status {
    Success,
    InvalidPacket,
    InvalidHandle,
    InvalidState,
    InvalidArgument,
    Unsupported,
};
class State {
public:
    explicit State(U64 expected_aruid) : aruid{expected_aruid} {}
    Status Initialize(std::span<const U32> packet, bool process_matches) {
        const auto request=GraphicsSupervisorProtocol::DecodeBootstrap(packet);
        if (!request) return Status::InvalidPacket;
        if (!process_matches) return Status::InvalidHandle;
        if (phase!=Phase::Created) return Status::InvalidState;
        if (request->applet_resource_user_id!=aruid)
            return Status::InvalidArgument;
        if (!GraphicsSupervisorProtocol::IsLocalBootstrap(*request))
            return Status::Unsupported;
        profile=GraphicsSupervisorProtocol::NativeGpuProfileForBootstrap(request->flags);
        phase=Phase::Initialized;
        return Status::Success;
    }
    Status InitializeTransferMemory(std::span<const U32> packet, bool owner_matches) {
        const auto request=GraphicsSupervisorProtocol::DecodeBootstrapTransferMemory(packet);
        if (!request) return Status::InvalidPacket;
        if (!owner_matches) return Status::InvalidHandle;
        if (phase!=Phase::Created) return Status::InvalidState;
        if (request->applet_resource_user_id!=aruid)
            return Status::InvalidArgument;
        // GSV 1 does not advertise a GPU architecture or feature grant.
        // Preserve the unknown profile, and leave real VA allocation to NVDRV.
        profile=0;
        phase=Phase::Initialized;
        return Status::Success;
    }
    Status BindProcess(std::span<const U32> packet, bool process_matches) {
        if (packet.size()<3 || packet[0]!=0x1b ||
            packet[1]!=0x80000000 || packet[2]!=2)
            return Status::InvalidPacket;
        if (!process_matches) return Status::InvalidHandle;
        if (phase!=Phase::Initialized) return Status::InvalidState;
        phase=Phase::ProcessBound;
        return Status::Success;
    }
    Status Complete(std::span<const U32> packet) {
        if (packet.size()<2 || packet[0]!=0x75 || packet[1]!=0)
            return Status::InvalidPacket;
        // The observed NS2 GSV boot sequence is 4 -> 101 -> 1402: some
        // SDKs never issue the optional SetCurrentProcessHandle (11). The
        // initial 4 already checked the copied KProcess and ARUID, so 101
        // may complete that authenticated bootstrap directly. Retain 11 as
        // an additional identity check when the guest does send it.
        if (phase!=Phase::Initialized && phase!=Phase::ProcessBound)
            return Status::InvalidState;
        phase=Phase::Ready;
        return Status::Success;
    }
    // libounce gsv.c _gsvBootstrapRoot: 126 is a mandatory u32 mode
    // query, and 120 is only sent for mode 1. Encore supports the ordinary
    // local HLE context path (mode 0), not mode 1's additional setup.
    // Lichii and EglantinePS5 return the same mode. Do not claim an
    // unknown feature bit or memory reservation.
    Status QuerySessionMode(std::span<const U32> packet, U32& mode) const {
        if (packet.size() < 2 || packet[0] != 16 + 126 || packet[1] != 0)
            return Status::InvalidPacket;
        if (phase != Phase::Ready) return Status::InvalidState;
        mode = 0;
        return Status::Success;
    }
    Status InitializeGpuContext(std::span<const U32> packet, U32 command) {
        if ((command!=401 && command!=402) ||
            packet.size()<2 || packet[0]!=16+command || packet[1]!=0)
            return Status::InvalidPacket;
        if (phase!=Phase::Ready) return Status::InvalidState;
        if (command==401) {
            gpu_initialized=true;
        } else if (!gpu_initialized) {
            return Status::InvalidState;
        } else {
            gpu_ready=true;
        }
        return Status::Success;
    }
    [[nodiscard]] Status CanDestroyGpuContext(std::span<const U32> packet,
                                               bool resources_released) const {
        // TIPC 403 has no input/output; do not revoke a live VA/session.
        if (packet.size()<2 || packet[0]!=16+403 || packet[1]!=0)
            return Status::InvalidPacket;
        if (phase!=Phase::Ready || !gpu_initialized || !resources_released)
            return Status::InvalidState;
        return Status::Success;
    }
    Status DestroyGpuContext(std::span<const U32> packet, bool resources_released) {
        const auto status = CanDestroyGpuContext(packet, resources_released);
        if (status != Status::Success) return status;
        gpu_initialized=false;
        gpu_ready=false;
        return Status::Success;
    }
    // Lichii nx2 and EglantinePS5 dispatch 1501-1503 to CheckPermission
    // with an empty success reply; libounce calls 1501 then 1502 after 101
    // and 126, without any memory/image handle or payload. These are
    // idempotent permission probes, NOT a Create->Initialize lifecycle.
    // Retain Encore's authenticated root bootstrap, TIPC header checks and
    // real backing/ownership guards for subsequent image commands.
    [[nodiscard]] Status CheckInterModuleImagePermission(
        std::span<const U32> packet, U32 command) const {
        if ((command != 1501 && command != 1502 && command != 1503) ||
            packet.size() < 2 || packet[0] != 16 + command || packet[1] != 0)
            return Status::InvalidPacket;
        return phase == Phase::Ready ? Status::Success : Status::InvalidState;
    }
    // Lichii and EglantinePS5 dispatch 494 as a resource-free GPU permission
    // query. This grants no device, worker, address space or GPU submission.
    [[nodiscard]] Status CheckGpuPermission494(std::span<const U32> packet) const {
        if (packet.size() < 2 || packet[0] != 16 + 494 || packet[1] != 0)
            return Status::InvalidPacket;
        return phase == Phase::Ready ? Status::Success : Status::InvalidState;
    }
    Status CanOpenGpuSession(std::span<const U32> packet, bool module_available) const {
        // Remote-memory 497 is the native SDK20+ form. The firmware-19
        // 496 carries a COPY TransferMemory handle and an additional size.
        // Its guest handle/owner/bounds are checked by the HLE dispatcher.
        const auto version = GraphicsSupervisorProtocol::DecodeGpuSessionVersion(packet);
        // Firmware 19.0.0 documents version 2; later SDK captures include
        // version 4 (Eglantine #574). Preserve both observed ABI versions.
        if (!version || (*version != 2 && *version != 4))
            return Status::InvalidPacket;
        return phase==Phase::Ready && module_available
            ? Status::Success : Status::InvalidState;
    }
    [[nodiscard]] Phase CurrentPhase() const {return phase;}
    [[nodiscard]] U32 NativeProfile() const {return profile;}
    [[nodiscard]] bool GpuContextReady() const {return gpu_ready;}
private:
    const U64 aruid;
    Phase phase{Phase::Created};
    U32 profile{};
    bool gpu_initialized{};
    bool gpu_ready{};
};
} // namespace Service::AM::GraphicsSupervisorBootstrap
