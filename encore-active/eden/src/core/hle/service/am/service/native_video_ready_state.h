// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <utility>

namespace Service::AM::VideoDecoderProtocol {
// Shared lifetime control for an auto-clearing input-ready event. The
// CoreTiming callback captures this shared state, never a session pointer.
// The event may be closed only after Detach and UnscheduleEvent complete.
class NativeVideoReadyState {
public:
    void Attach(std::function<void()> pulse) {
        std::scoped_lock lock{m_mutex};
        m_pulse = std::move(pulse);
    }
    void Set(bool running, bool room) {
        std::scoped_lock lock{m_mutex};
        m_running = running;
        m_room = room;
    }
    void SetRoom(bool room) {
        std::scoped_lock lock{m_mutex};
        m_room = room;
    }
    void SetFed(bool fed) {
        std::scoped_lock lock{m_mutex};
        m_fed = fed;
        if (!fed) m_idle_ticks = 0;
    }
    /// Periodic re-signal (every 4 ms). Before the client has fed the decoder,
    /// pulse only every IdleTicksPerSignal ticks: Monster Hunter Stories 3's
    /// movie player waits on this event with an 8 ms timeout and only starts
    /// its decoder thread once a wait times out. A 4 ms pulse never let it time
    /// out, so its intro movie never started.
    void Tick() {
        std::scoped_lock lock{m_mutex};
        if (!m_fed && ++m_idle_ticks % IdleTicksPerSignal != 0) return;
        if (m_running && m_room && m_pulse) m_pulse();
    }
    static constexpr std::uint32_t IdleTicksPerSignal = 4; // 16 ms at a 4 ms tick
    void Notify() {
        std::scoped_lock lock{m_mutex};
        if (m_running && m_room && m_pulse) m_pulse();
    }
    void Detach() {
        std::scoped_lock lock{m_mutex};
        m_running = false;
        m_room = false;
        m_fed = false;
        m_idle_ticks = 0;
        m_pulse = {};
    }
private:
    std::mutex m_mutex;
    bool m_running{};
    bool m_room{};
    bool m_fed{};
    std::uint32_t m_idle_ticks{};
    std::function<void()> m_pulse;
};
} // namespace Service::AM::VideoDecoderProtocol
