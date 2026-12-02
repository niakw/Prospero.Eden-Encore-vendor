// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <cstdio>

#include "audio_in_silence.h"
#include "audio_core/audio_core.h"
#include "audio_core/audio_manager.h"
#include "audio_core/device/audio_buffer.h"
#include "audio_core/device/device_session.h"
#include "audio_core/sink/sink_stream.h"
#include "core/core.h"
#include "core/core_timing.h"
#include "core/guest_memory.h"
#include "core/memory.h"

#include "core/hle/kernel/k_process.h"

namespace AudioCore {

using namespace std::literals;
constexpr auto INCREMENT_TIME{5ms};

DeviceSession::DeviceSession(Core::System& system_)
    : system{system_}, thread_event{Core::Timing::CreateEvent(
                           "AudioOutSampleTick",
                           [this](s64 time, std::chrono::nanoseconds) { return ThreadFunc(); })} {}

DeviceSession::~DeviceSession() {
    Finalize();
}

Result DeviceSession::Initialize(std::string_view name_, SampleFormat sample_format_,
                                 u16 channel_count_, size_t session_id_, Kernel::KProcess* handle_,
                                 u64 applet_resource_user_id_, Sink::StreamType type_) {
    if (stream) {
        Finalize();
    }
    name = fmt::format("{}-{}", name_, session_id_);
    type = type_;
    sample_format = sample_format_;
    channel_count = channel_count_;
    session_id = session_id_;
    handle = handle_;
    handle->Open(system.Kernel());
    applet_resource_user_id = applet_resource_user_id_;

    if (type == Sink::StreamType::In) {
        sink = &system.AudioCore().GetInputSink();
    } else {
        sink = &system.AudioCore().GetOutputSink();
    }
    stream = sink->AcquireSinkStream(system, channel_count, name, type);
    initialized = true;
    return ResultSuccess;
}

void DeviceSession::Finalize() {
    if (initialized) {
        Stop();
        sink->CloseStream(stream);
        stream = nullptr;
    }

    if (handle) {
        handle->Close(system.Kernel());
        handle = nullptr;
    }
}

void DeviceSession::Start() {
    if (stream) {
        stream->Start();
        system.CoreTiming().ScheduleLoopingEvent(std::chrono::nanoseconds::zero(), INCREMENT_TIME,
                                                 thread_event);
    }
}

void DeviceSession::Stop() {
    if (stream) {
        stream->Stop();
        system.CoreTiming().UnscheduleEvent(thread_event, {});
    }
}

void DeviceSession::ClearBuffers() {
    if (stream) {
        stream->ClearQueue();
    }
}

void DeviceSession::AppendBuffers(std::span<const AudioBuffer> buffers) {
    for (const auto& buffer : buffers) {
        // Guest AudioIn sizes must describe complete PCM16 frames. The
        // original code divided by channel_count before validating it and
        // allocated tmp_samples even when the silent sink did not need it.
        if (type == Sink::StreamType::In &&
            !Eden::IsValidAudioInBufferShape(buffer.size, channel_count)) {
            continue;
        }
        Sink::SinkBuffer new_buffer{
            .frames = buffer.size / (channel_count * sizeof(s16)),
            .frames_played = 0,
            .tag = buffer.tag,
            .consumed = false,
        };

        if (type == Sink::StreamType::In) {
            // Silent AudioIn owns no guest samples until ReleaseBuffer.
            // Never allocate a guest-sized temporary buffer just to discard it.
            stream->AppendBuffer(new_buffer, std::span<s16>{});
        } else {
            tmp_samples.resize_destructive(buffer.size / sizeof(s16));
#ifdef PS5_NATIVE
            // R457 FC27 crashes at Impl::GetSpan(+0x10) on a null Impl during
            // AudioOut::Start. Preserve the guest audio stream timing while
            // the process's memory map is absent; do NOT read guest pointers.
            // This fallback applies only to the unavailable-memory phase,
            // not to valid but unmapped buffers (existing path below).
            if (!handle || !handle->GetMemory().ReadyForAudioRead()) {
                std::fill_n(tmp_samples.data(), buffer.size / sizeof(s16), s16{0});
                stream->AppendBuffer(new_buffer, tmp_samples);
                static std::atomic_flag warned = ATOMIC_FLAG_INIT;
                if (!warned.test_and_set(std::memory_order_relaxed))
                    std::fprintf(stderr,
                                 "EDEN_NS1_AUDIO_MEMORY_UNREADY temporary_silence=1; "
                                 "check process memory lifetime and page table\n");
                continue;
            }
#endif
            Core::Memory::CpuGuestMemory<s16, Core::Memory::GuestMemoryFlags::UnsafeRead> samples(
                handle->GetMemory(), buffer.samples, buffer.size / sizeof(s16));
            stream->AppendBuffer(new_buffer, samples);
        }
    }
}

void DeviceSession::ReleaseBuffer(const AudioBuffer& buffer) const {
    if (type == Sink::StreamType::In) {
        // The upstream copy assumes that samples.size() * sizeof(s16) is
        // identical to the requested byte count. Odd lengths otherwise
        // overread the vector; reject malformed, oversized or stale buffers.
        if (!stream || !handle ||
            !Eden::IsValidAudioInBufferShape(buffer.size, channel_count) ||
            buffer.size == 0) {
            return;
        }
        auto& memory = handle->GetMemory();
#ifdef PS5_NATIVE
        // This readiness probe belongs to the native memory implementation.
        if (!memory.ReadyForAudioRead()) {
            return;
        }
#endif
        if (!memory.IsValidVirtualAddressRange(Common::ProcessAddress{buffer.samples},
                                                buffer.size)) {
            return;
        }
        auto samples{stream->ReleaseBuffer(buffer.size / sizeof(s16))};
        if (samples.size() != buffer.size / sizeof(s16)) {
            return;
        }
        memory.WriteBlockUnsafe(buffer.samples, samples.data(), buffer.size);
    }
}

bool DeviceSession::IsBufferConsumed(const AudioBuffer& buffer) const {
    return played_sample_count >= buffer.end_timestamp;
}

void DeviceSession::SetVolume(f32 volume) const {
    if (stream) {
        stream->SetSystemVolume(volume);
    }
}

u64 DeviceSession::GetPlayedSampleCount() const {
    return played_sample_count;
}

std::optional<std::chrono::nanoseconds> DeviceSession::ThreadFunc() {
    played_sample_count = stream->GetExpectedPlayedSampleCount();
    if (type == Sink::StreamType::Out) {
        system.AudioCore().GetAudioManager().SetEvent(Event::Type::AudioOutManager, true);
    } else {
        system.AudioCore().GetAudioManager().SetEvent(Event::Type::AudioInManager, true);
    }
    return std::nullopt;
}

void DeviceSession::SetRingSize(u32 ring_size) {
    stream->SetRingSize(ring_size);
}

} // namespace AudioCore
