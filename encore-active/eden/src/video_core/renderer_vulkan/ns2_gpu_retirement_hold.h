// SPDX-License-Identifier: GPL-3.0-or-later
// GPU retirement ownership holder used by the native Vulkan buffer cache.
// A ticket is NOT proof of completion: the consumer MUST supply a monotonic
// completion snapshot from the real GPU timeline semaphore before collection.
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <type_traits>
#include <utility>

namespace Vulkan::NS2Research {
template <class Owner, std::size_t Capacity = 256>
class GpuRetirementHold final {
    static_assert(Capacity > 0);
    // An allocation may fail before entry construction. Never allow a
    // throwing owner move to drop a VkBuffer on an admission exception.
    static_assert(std::is_nothrow_move_constructible_v<Owner>);
    static_assert(std::is_nothrow_destructible_v<Owner>);
    struct Entry {
        Entry(Owner&& value, std::uint64_t tick) noexcept
            : owner(std::move(value)), submission_tick(tick) {}
        Owner owner;
        std::uint64_t submission_tick{};
    };
public:
    GpuRetirementHold() = default;
    GpuRetirementHold(const GpuRetirementHold&) = delete;
    GpuRetirementHold& operator=(const GpuRetirementHold&) = delete;

    // On failure owner remains with the caller: never accidentally destroy an
    // in-flight VkBuffer or staging allocation while falling back.
    [[nodiscard]] bool TryRetain(Owner&& owner, std::uint64_t submission_tick) {
        if (!submission_tick ||
            (!entries_.empty() && submission_tick < entries_.back().submission_tick))
            return false;
        // Capacity is a pressure watermark. Never force submission of the
        // recording tick merely because all retained owners belong to it.
        if (entries_.size() >= Capacity &&
            entries_.front().submission_tick < submission_tick)
            return false;
        entries_.emplace_back(std::move(owner), submission_tick);
        return true;
    }
    // This argument must come from KnownGpuTick()/equivalent real completion,
    // never Scheduler::CurrentTick() or a frame counter.
    std::size_t RetireCompleted(std::uint64_t known_gpu_completed_tick) {
        if (!known_gpu_completed_tick) return 0;
        std::size_t released = 0;
        while (!entries_.empty() &&
               entries_.front().submission_tick <= known_gpu_completed_tick) {
            entries_.pop_front();
            ++released;
        }
        return released;
    }
    // Device-lost / failed-submit shutdown: do not release a GPU allocation
    // that may still be referenced. Deliberately leak the actual owners.
    // Only valid for pointer-like owners supporting release().
    void AbandonUnsafeOwners() noexcept
        requires requires (Owner& value) { value.release(); }
    {
        for (auto& entry : entries_) (void)entry.owner.release();
        entries_.clear();
    }
    [[nodiscard]] std::size_t Outstanding() const noexcept { return entries_.size(); }
    [[nodiscard]] std::uint64_t OldestTick() const noexcept {
        return entries_.empty() ? 0 : entries_.front().submission_tick;
    }
private:
    std::deque<Entry> entries_;
};
} // namespace Vulkan::NS2Research
