// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <new>
#include <utility>
#include <vector>

namespace Vulkan {

// Successful native QMD3 compute pipelines are reused only after the caller
// proves the same live GPU process, channel bind epoch and complete SPIR-V
// payload. Each resident entry retains a copy of the SPIR-V words as its
// lookup key, so the cache is bounded by a byte budget instead of an arbitrary
// module word count or entry count. SPIR-V and Vulkan do not limit module word
// count; a valid module larger than the whole budget remains a one-shot
// dispatch and is simply not retained.
template <typename Entry>
class NativeComputeReuseCache final {
public:
    // Retained SPIR-V words plus fixed wrapper overhead, in bytes.
    static constexpr std::size_t kBudgetBytes = 16ULL * 1024 * 1024;
    static constexpr std::size_t kEntryOverheadBytes = 1024;

    // Bytes charged for one entry: the copied words plus fixed bookkeeping.
    // Saturates instead of wrapping so an oversized module fails Fits().
    [[nodiscard]] static constexpr std::size_t EntryBytes(
        std::size_t word_count) noexcept {
        constexpr std::size_t word_bytes = sizeof(std::uint32_t);
        constexpr std::size_t saturated = ~std::size_t{0};
        if (word_count > (saturated - kEntryOverheadBytes) / word_bytes)
            return saturated;
        return kEntryOverheadBytes + word_count * word_bytes;
    }

    [[nodiscard]] static constexpr bool Fits(std::size_t word_count) noexcept {
        return EntryBytes(word_count) <= kBudgetBytes;
    }

    // Returns the first matching entry and marks it most recently used.
    template <typename Match>
    [[nodiscard]] Entry* Find(Match&& match) {
        for (auto it = entries_.begin(); it != entries_.end(); ++it) {
            if (!match(*it))
                continue;
            // The matching entry becomes the newest one; entries before it
            // shift back, so eviction still removes the oldest entry first.
            std::rotate(it, it + 1, entries_.end());
            return &entries_.back();
        }
        return nullptr;
    }

    // Retains one entry inside the byte budget. Evicts least-recently-used
    // entries first. Returns false without changing the cache when the entry
    // alone exceeds the budget or allocation fails.
    bool Insert(Entry&& entry) {
        const std::size_t cost = EntryBytes(entry.words.size());
        if (cost > kBudgetBytes)
            return false;
        while (!entries_.empty() && resident_bytes_ > kBudgetBytes - cost) {
            resident_bytes_ -= EntryBytes(entries_.front().words.size());
            entries_.erase(entries_.begin());
        }
        try {
            entries_.push_back(std::move(entry));
        } catch (const std::bad_alloc&) {
            return false;
        }
        resident_bytes_ += cost;
        return true;
    }

    [[nodiscard]] std::size_t Size() const noexcept { return entries_.size(); }
    [[nodiscard]] std::size_t ResidentBytes() const noexcept { return resident_bytes_; }
    [[nodiscard]] const std::vector<Entry>& Entries() const noexcept { return entries_; }

private:
    std::vector<Entry> entries_;
    std::size_t resident_bytes_{};
};

} // namespace Vulkan
