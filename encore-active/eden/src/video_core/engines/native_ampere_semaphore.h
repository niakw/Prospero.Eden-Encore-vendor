// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Ampere 0xC797 host SEM_EXECUTE 0x1b: isolated from Maxwell semaphore
// state and methods. All comparisons operate on the guest u32 payload.
#include <cstdint>
#include <optional>

namespace Tegra::Engines::NativeSemaphore {
[[nodiscard]] constexpr std::uint64_t Address(std::uint32_t high,
                                               std::uint32_t low) noexcept {
    return (std::uint64_t{high & 0x01ffffffU} << 32) |
           std::uint64_t{low & ~3U};
}
// NVIDIA C76F SEMAPHOREA/B: a 40-bit address, with word-aligned low bits.
[[nodiscard]] constexpr std::uint64_t LegacyAddress(std::uint32_t high,
                                                     std::uint32_t low) noexcept {
    return (std::uint64_t{high & 0xffU} << 32) | std::uint64_t{low & ~3U};
}
// Translate the legacy operation into the existing SEM_EXECUTE comparator.
// ACQ_GEQ uses wrapping signed subtraction, not strict unsigned GEQ.
// Only 4-byte releases can use the current strict word retirement owner;
// never truncate a 16-byte payload/timestamp or execute an unknown reduction.
[[nodiscard]] constexpr std::optional<std::uint32_t> DecodeLegacyControl(
    std::uint32_t control) noexcept {
    constexpr std::uint32_t op_mask = 0x1fU;
    constexpr std::uint32_t acquire_switch = 1U << 12;
    constexpr std::uint32_t release_wfi = 1U << 20;
    constexpr std::uint32_t release_size = 1U << 24;
    switch (control & op_mask) {
    case 1:
    case 4:
    case 8:
        if (control & ~(op_mask | acquire_switch)) return std::nullopt;
        return (control & op_mask) == 1 ? 0U : (control & op_mask) == 4 ? 3U : 4U;
    case 2:
        if (!(control & release_size) ||
            (control & ~(op_mask | release_wfi | release_size))) return std::nullopt;
        return 1U;
    default:
        return std::nullopt;
    }
}
[[nodiscard]] constexpr bool IsAddressAdmissible(std::uint64_t address) noexcept {
    return address < (std::uint64_t{1} << 49) && !(address & 3U) &&
           address <= (std::uint64_t{1} << 49) - sizeof(std::uint32_t);
}
[[nodiscard]] constexpr std::optional<bool> AcquireReady(
    std::uint32_t operation, std::uint32_t observed,
    std::uint32_t expected) noexcept {
    switch (operation) {
    case 0: return observed == expected;
    case 2: return observed >= expected;
    case 3: return static_cast<std::int32_t>(observed - expected) >= 0;
    case 4: return (observed & expected) != 0;
    case 5: return (observed & expected) == 0;
    default: return std::nullopt; // release 1 and invalid 6/7 are not waits
    }
}
static_assert(Address(0x10001, 0x1043) == 0x1000100001040ULL);
static_assert(IsAddressAdmissible(0x1000100001040ULL));
static_assert(!IsAddressAdmissible(std::uint64_t{1} << 49));
static_assert(AcquireReady(0, 3, 3) == true);
static_assert(AcquireReady(2, 4, 3) == true);
static_assert(AcquireReady(3, 0, 0xffffffffU) == true);
static_assert(AcquireReady(4, 4, 4) == true);
static_assert(AcquireReady(5, 0, 1) == true);
static_assert(!AcquireReady(6, 0, 0));
} // namespace Tegra::Engines::NativeSemaphore
