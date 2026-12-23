// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Native Ampere graphics CBUF reads: 64-KiB hardware window, 49-bit GPU VA.
// Does not change the common Maxwell/NS1 CBUF reader.
#include <cstdint>
#include <optional>

namespace VideoCommon {
[[nodiscard]] constexpr bool NativeGraphicsCbufWordAdmissible(
    bool enabled, std::uint64_t base, std::uint64_t declared_bytes,
    std::uint32_t byte_offset) noexcept {
    constexpr std::uint64_t va_limit = std::uint64_t{1} << 49;
    constexpr std::uint32_t window_bytes = 0x10000U;
    constexpr std::uint32_t word_bytes = sizeof(std::uint32_t);
    return enabled && base != 0 && base < va_limit &&
           (byte_offset & (word_bytes - 1)) == 0 &&
           byte_offset <= window_bytes - word_bytes &&
           declared_bytes >= word_bytes &&
           byte_offset <= declared_bytes - word_bytes &&
           byte_offset <= va_limit - base &&
           word_bytes <= va_limit - base - byte_offset;
}
// The root table alias is used only when the physical CBUF is unbound.
[[nodiscard]] constexpr bool NativeRootTableAlias(std::uint32_t bank, bool enabled) noexcept {
    return bank == 17 && !enabled;
}

template <typename RootTables>
[[nodiscard]] constexpr bool NativeRootTableSpan(const RootTables& roots,
                                                std::uint32_t first,
                                                std::uint64_t last_word,
                                                bool aligned_stride = true) noexcept {
    static_assert(sizeof(roots.tables) == 8 * 256);
    return roots.loaded && aligned_stride && (first & 3U) == 0 &&
           (last_word & 3U) == 0 && last_word >= first &&
           last_word <= sizeof(roots.tables) - sizeof(std::uint32_t);
}

template <typename RootTables>
[[nodiscard]] constexpr std::optional<std::uint32_t> NativeRootTableWord(
    const RootTables& roots, std::uint32_t offset) noexcept {
    if (!NativeRootTableSpan(roots, offset, offset)) {
        return std::nullopt;
    }
    return roots.tables[offset / 256][(offset % 256) / sizeof(std::uint32_t)];
}
// Native BRX table reads retain the original 256-byte bank boundary.
// The lowered Maxwell bank-17 alias is for shader-visible CBUF loads only.
template <typename RootTables>
[[nodiscard]] constexpr std::optional<std::uint32_t> NativeRootBankWord(
    const RootTables& roots, std::uint32_t bank,
    std::uint32_t offset) noexcept {
    if (bank < 24 || bank > 31 || (offset & 3U) ||
        offset > 256U - sizeof(std::uint32_t)) {
        return std::nullopt;
    }
    return NativeRootTableWord(roots, (bank - 24U) * 256U + offset);
}

// Root-table SSBO descriptors are register bytes, never GMMU addresses.
// An eight-byte pointer at the end of the last table is legal; a size word
// is used only when its entire eight bytes are present.
struct NativeRootTableStorageDescriptor {
    std::uint64_t address{};
    std::uint64_t size{};
    bool has_size_word{};
};
template <typename RootTables>
[[nodiscard]] constexpr std::optional<NativeRootTableStorageDescriptor>
NativeRootTableStorageWords(const RootTables& roots, std::uint32_t offset) noexcept {
    constexpr std::uint64_t bytes = sizeof(roots.tables);
    if (!roots.loaded || (offset & 3U) != 0 ||
        std::uint64_t{offset} > bytes - sizeof(std::uint64_t)) {
        return std::nullopt;
    }
    const auto read_u64 = [&](std::uint32_t at) {
        const std::uint64_t lo = *NativeRootTableWord(roots, at);
        const std::uint64_t hi = *NativeRootTableWord(roots, at + 4);
        return lo | (hi << 32);
    };
    NativeRootTableStorageDescriptor out{};
    out.address = read_u64(offset);
    out.has_size_word = std::uint64_t{offset} <= bytes - 2 * sizeof(std::uint64_t);
    if (out.has_size_word) {
        out.size = read_u64(offset + 8);
    }
    return out;
}
} // namespace VideoCommon
