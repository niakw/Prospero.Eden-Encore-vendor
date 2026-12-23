// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <algorithm>
#include <array>
#include <cstdio>
#include <functional>
#include <cstring>
#include <mutex>
#include <optional>
#include <span>
#include "core/hle/service/nvdrv/devices/native_gpu_context.h"
#include <string>
#include <utility>
#include "common/logging.h"
#include "core/hle/service/nvdrv/devices/nvdevice.h"

namespace Service::Nvidia::Devices {
class nx2_stub_device final : public nvdevice {
public:
    using TsgChannelVerifier = std::function<bool(NvCore::SessionId, DeviceFD)>;
    using TsgChannelController =
        std::function<NvResult(NvCore::SessionId, DeviceFD, bool)>;
    using TsgChannelClaimer = std::function<bool(NvCore::SessionId, DeviceFD)>;
    using TsgChannelReleaser = std::function<void(NvCore::SessionId, DeviceFD)>;
    explicit nx2_stub_device(Core::System& system_, std::string name_,
                             TsgChannelVerifier verify_channel_ = {},
                             TsgChannelController control_channel_ = {},
                             TsgChannelClaimer claim_channel_ = {},
                             TsgChannelReleaser release_channel_ = {})
        : nvdevice{system_}, name{std::move(name_)},
          verify_channel{std::move(verify_channel_)},
          control_channel{std::move(control_channel_)},
          claim_channel{std::move(claim_channel_)},
          release_channel{std::move(release_channel_)} {}
    NvResult Ioctl1(DeviceFD fd, Ioctl command, std::span<const u8> input,
                    std::span<u8> output) override {
        return Stub(fd, command, input, output, {});
    }
    NvResult Ioctl2(DeviceFD fd, Ioctl command, std::span<const u8> input,
                    std::span<const u8> inline_input, std::span<u8> output) override {
        (void)inline_input;
        return Stub(fd, command, input, output, {});
    }
    NvResult Ioctl3(DeviceFD fd, Ioctl command, std::span<const u8> input,
                    std::span<u8> output, std::span<u8> inline_output) override {
        return Stub(fd, command, input, output, inline_output);
    }
    void OnOpen(NvCore::SessionId session, DeviceFD fd) override {
        tsg_owner = session;
#ifdef PS5_NATIVE
        std::fprintf(stderr, "EDEN_NS2_TSG_OPEN name=%s fd=%d\n", name.c_str(),
                     static_cast<int>(fd));
#endif
        LOG_WARNING(Service_NVDRV, "(STUBBED) {} opened as fd {}", name, fd);
    }
    void OnClose(DeviceFD fd) override {
        (void)fd;
#ifdef PS5_NATIVE
        {
            const std::scoped_lock trace_lock{tsg_mutex};
            unsigned bound = 0;
            for (const auto& member : tsg_bindings)
                bound += member ? 1U : 0U;
            std::fprintf(stderr,
                         "EDEN_NS2_TSG_CLOSE name=%s fd=%d bound=%u enabled=%u\n",
                         name.c_str(), static_cast<int>(fd), bound, tsg_enabled ? 1U : 0U);
        }
#endif
        (void)SetTsgEnabled(false);
        const std::scoped_lock lock{tsg_mutex};
        if (tsg_owner && release_channel) {
            for (const auto& member : tsg_bindings)
                if (member)
                    release_channel(*tsg_owner, member->channel_fd);
        }
        tsg_bindings.fill(std::nullopt);
        tsg_enabled = false;
        tsg_interleave_level = 0;
        tsg_timeslice_us = 1024;
        tsg_owner.reset();
    }
private:
    // The guest TSG ABI is shared by Linux and PS5. The same owner and epoch
    // checks apply before either backend can admit a native channel.
    // Switch 2 NVGPU_TSG_IOCTL_BIND_CHANNEL(_EX) really links a GPU channel
    // FD to a process-owned TSG subcontext. Unlike the old generic stub, no
    // foreign FD, invalid VEID or duplicate conflicting association succeeds.
    NvResult BindTsgChannel(std::span<const u8> input, std::span<u8> output,
                            bool extended) {
        const auto request = DecodeNativeTsgBinding(input, extended);
        if (!request || output.size() < input.size())
            return NvResult::InvalidSize;
        const std::scoped_lock lock{tsg_mutex};
        if (!tsg_owner || !verify_channel ||
            !verify_channel(*tsg_owner, request->channel_fd))
            return NvResult::InvalidState;
        for (auto& current : tsg_bindings) {
            if (current && current->channel_fd == request->channel_fd) {
                if (current->subcontext_id != request->subcontext_id)
                    return NvResult::AlreadyAllocated;
                std::copy(input.begin(), input.end(), output.begin());
                return NvResult::Success;
            }
        }
        for (auto& current : tsg_bindings) {
            if (!current) {
                // Same-process validation does not prevent two TSG sessions
                // from claiming the SAME GPU FD. Reserve that FD atomically
                // with its real nvhost_gpu owner before publishing a binding.
                if (!claim_channel || !release_channel ||
                    !claim_channel(*tsg_owner, request->channel_fd))
                    return NvResult::InvalidState;
                // A TSG can be enabled before its first channel is bound.
                // Apply its committed state before publishing the association.
                if (tsg_enabled) {
                    if (!control_channel) {
                        release_channel(*tsg_owner, request->channel_fd);
                        return NvResult::InvalidState;
                    }
                    const auto status =
                        control_channel(*tsg_owner, request->channel_fd, true);
                    if (status != NvResult::Success) {
                        release_channel(*tsg_owner, request->channel_fd);
                        return status; // Never publish an unenabled member.
                    }
                }
                current = *request;
                std::copy(input.begin(), input.end(), output.begin());
                return NvResult::Success;
            }
        }
        return NvResult::InsufficientMemory;
    }
    [[nodiscard]] bool HasBoundTsgChannels() const {
        for (const auto& current : tsg_bindings) {
            if (current)
                return true;
        }
        return false;
    }

    NvResult SetTsgEnabled(bool enabled) {
        const std::scoped_lock lock{tsg_mutex};
        if (!tsg_owner || !verify_channel || !control_channel)
            return NvResult::InvalidState;

        std::array<DeviceFD, NativeGpuSubcontextCount> channels{};
        size_t count{};
        for (const auto& current : tsg_bindings) {
            if (!current) continue;
            if (!verify_channel(*tsg_owner, current->channel_fd))
                return NvResult::InvalidState;
            channels[count++] = current->channel_fd;
        }

        // NVIDIA treats an empty TSG enable as a no-op.
        if (count == 0) {
            tsg_enabled = enabled;
            return NvResult::Success;
        }

        const bool previous_enabled = tsg_enabled;
        size_t committed{};
        for (; committed < count; ++committed) {
            const auto result =
                control_channel(*tsg_owner, channels[committed], enabled);
            if (result != NvResult::Success) {
                // Restore the prior TSG-visible state instead of assuming that
                // every enable is paired with a preceding disable.
                while (committed != 0) {
                    --committed;
                    (void)control_channel(*tsg_owner, channels[committed],
                                          previous_enabled);
                }
                return result;
            }
        }
        tsg_enabled = enabled;
        return NvResult::Success;
    }

    NvResult ConfigureTsgScheduling(std::span<const u8> input,
                                    std::span<u8> output, bool interleave) {
        const size_t expected = interleave ? 8 : 4;
        if (input.size() < expected)
            return NvResult::InvalidSize;

        u32 value{};
        std::memcpy(&value, input.data(), sizeof(value));
        if (interleave) {
            // Ounce/nvgpu accepts LOW/MEDIUM/HIGH only.
            if (value > 2)
                return NvResult::BadParameter;
        } else if (value < 1000 || value > 50000) {
            return NvResult::BadParameter;
        }

        const std::scoped_lock lock{tsg_mutex};
        if (HasBoundTsgChannels()) {
            // Lichii and EglantinePS5 accept the TSG scheduling ioctls with an
            // input-echoing success. Encore has no real runlist reload, so it
            // records the requested value without claiming preemption.
            LOG_WARNING(Service_NVDRV,
                        "(STUBBED) {} scheduling change after bind accepted: value={}",
                        name, value);
        }

        if (interleave)
            tsg_interleave_level = value;
        else
            tsg_timeslice_us = value;

        if (output.size() >= expected)
            std::copy_n(input.begin(), expected, output.begin());
        return NvResult::Success;
    }

    NvResult GetTsgTimeslice(std::span<u8> output) {
        if (output.size() < sizeof(u32))
            return NvResult::InvalidSize;
        const std::scoped_lock lock{tsg_mutex};
        const u32 value = tsg_timeslice_us;
        std::memcpy(output.data(), &value, sizeof(value));
        return NvResult::Success;
    }

    // Lichii and EglantinePS5 serve /dev/nvhost-tsg-gpu with a logged,
    // input-echoing success for every ioctl they do not model. Returning
    // NotImplemented for setup or telemetry ioctls made the guest treat the
    // TSG as unusable (MKW's Prepare Thread then dereferenced a null object).
    NvResult EchoUnknownTsgIoctl(DeviceFD fd, Ioctl command,
                                 std::span<const u8> input, std::span<u8> output,
                                 std::span<u8> inline_output) {
        LOG_WARNING(Service_NVDRV,
                    "(STUBBED) {} fd={} ioctl={:08X} group={:01X} command={:02X} in={:#x}",
                    name, fd, command.raw, command.group, command.cmd, input.size());
        // Echo the input (in/out ioctls keep their fields), zero the rest.
        std::fill(output.begin(), output.end(), u8{0});
        std::copy_n(input.begin(), std::min(input.size(), output.size()), output.begin());
        std::fill(inline_output.begin(), inline_output.end(), u8{0});
        return NvResult::Success;
    }

    NvResult TsgIoctl(DeviceFD fd, Ioctl command, std::span<const u8> input,
                      std::span<u8> output, std::span<u8> inline_output) {
        switch (static_cast<u32>(command.raw)) {
        case 0xC0045401U: // BIND_CHANNEL: s32 channel FD
            return BindTsgChannel(input, output, false);
        case 0xC018540BU: // BIND_CHANNEL_EX: s32 FD, u32 VEID, reserved[4]
            return BindTsgChannel(input, output, true);
        case 0xC0085407U: // Ounce SET_RUNLIST_INTERLEAVE: u32 level + reserved
            return ConfigureTsgScheduling(input, output, true);
        case 0xC0045408U: // Ounce SET_TIMESLICE: u32 microseconds
            return ConfigureTsgScheduling(input, output, false);
        case 0x8004540AU: // Ounce GET_TIMESLICE: output u32 microseconds
            return GetTsgTimeslice(output);
        case 0x00005403U: // ENABLE
            if (!input.empty() || !output.empty()) return NvResult::InvalidSize;
            return SetTsgEnabled(true);
        case 0x00005404U: // DISABLE
            if (!input.empty() || !output.empty()) return NvResult::InvalidSize;
            return SetTsgEnabled(false);
        case 0x00005405U: // PREEMPT
        case 0xC0105409U: // EVENT_ID_CTRL
        case 0xC018540CU: // READ_SINGLE_SM_ERROR_STATE
        case 0xC008540DU: // Ounce SET_L2_SECTOR_PROMOTION
            return EchoUnknownTsgIoctl(fd, command, input, output, inline_output);
        case 0xC0045402U: { // UNBIND_CHANNEL
            const auto request = DecodeNativeTsgBinding(input, false);
            if (!request || output.size() < input.size())
                return NvResult::InvalidSize;
            const std::scoped_lock lock{tsg_mutex};
            for (auto& current : tsg_bindings) {
                if (current && current->channel_fd == request->channel_fd) {
                    if (!tsg_owner || !release_channel || !control_channel)
                        return NvResult::InvalidState;
                    // Detaching an active group member must revoke its
                    // submission right before freeing exclusive ownership.
                    // Failed revocation leaves the binding intact for retry.
                    if (tsg_enabled) {
                        const auto status =
                            control_channel(*tsg_owner, request->channel_fd, false);
                        if (status != NvResult::Success)
                            return status;
                    }
                    release_channel(*tsg_owner, request->channel_fd);
                    current.reset();
                    std::copy(input.begin(), input.end(), output.begin());
                    return NvResult::Success;
                }
            }
            return NvResult::BadParameter;
        }
        default:
            return EchoUnknownTsgIoctl(fd, command, input, output, inline_output);
        }
    }
    NvResult Stub(DeviceFD fd, Ioctl command, std::span<const u8> input,
                  std::span<u8> output, std::span<u8> inline_output) {
        if (name == "/dev/nvhost-tsg-gpu")
            return TsgIoctl(fd, command, input, output, inline_output);
        LOG_WARNING(Service_NVDRV,
                    "(NOT IMPLEMENTED) {} fd={} ioctl={:08X} group={:01X} command={:02X} in={:#x}",
                    name, fd, command.raw, command.group, command.cmd, input.size());
        // not implemented yet on Encore: opening an unknown Switch 2 nvhost
        // node is allowed so NVN can continue discovery, but an unknown ioctl
        // must never be acknowledged with fabricated output/state.
        (void)output;
        (void)inline_output;
        return NvResult::NotImplemented;
    }
    std::string name;
    TsgChannelVerifier verify_channel;
    TsgChannelController control_channel;
    TsgChannelClaimer claim_channel;
    TsgChannelReleaser release_channel;
    std::mutex tsg_mutex;
    std::optional<NvCore::SessionId> tsg_owner;
    std::array<std::optional<NativeTsgBinding>, NativeGpuSubcontextCount>
        tsg_bindings{};
    bool tsg_enabled{};
    // Match nvgpu defaults until the Ounce setup ioctls override them before
    // channel binding. Values are retained as real TSG configuration state.
    u32 tsg_interleave_level{};
    u32 tsg_timeslice_us{1024};
};
} // namespace Service::Nvidia::Devices
