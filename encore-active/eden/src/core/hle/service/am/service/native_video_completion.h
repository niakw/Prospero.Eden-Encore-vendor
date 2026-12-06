// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace Service::AM::VideoDecoderProtocol {
// One monotonic decoder syncpoint backs all image reservations. Completing
// image N cannot expose N until every preceding reservation is retired.
// IPC handlers serialize this ledger; it never allocates on completion.
class NativeVideoCompletion {
public:
    using Value = std::uint32_t;
    static constexpr std::size_t Capacity = 256;

    void Reset(Value base) noexcept {
        m_reserved = m_published = base;
        m_ready.fill(false);
    }
    [[nodiscard]] std::optional<Value> Reserve() noexcept {
        if (m_reserved == std::numeric_limits<Value>::max() ||
            m_reserved - m_published >= Capacity) return {};
        const Value value = ++m_reserved;
        m_ready[value % Capacity] = false;
        return value;
    }
    // Only the latest reservation, not yet exposed to IPC, may roll back.
    void Rollback(Value value) noexcept {
        if (value == m_reserved && value > m_published &&
            !m_ready[value % Capacity]) --m_reserved;
    }
    [[nodiscard]] bool Outstanding(Value value) const noexcept {
        return value > m_published && value <= m_reserved &&
               !m_ready[value % Capacity];
    }
    template <typename Publish>
    void Complete(Value value, Publish&& publish) {
        if (!Outstanding(value)) return;
        m_ready[value % Capacity] = true;
        Drain(publish);
    }
    // Explicit terminal cancellation, not a decoded output. No pixels or
    // output metadata may be manufactured for the cancelled reservations.
    template <typename Publish>
    void CancelAll(Publish&& publish) {
        for (Value value = m_published; value < m_reserved;) {
            ++value;
            m_ready[value % Capacity] = true;
        }
        Drain(publish);
    }
private:
    template <typename Publish>
    void Drain(Publish& publish) {
        while (m_published < m_reserved && m_ready[(m_published + 1U) % Capacity]) {
            const Value next = m_published + 1U;
            publish();
            m_ready[next % Capacity] = false;
            m_published = next;
        }
    }
    std::array<bool, Capacity> m_ready{};
    Value m_reserved{}, m_published{};
};
} // namespace Service::AM::VideoDecoderProtocol
