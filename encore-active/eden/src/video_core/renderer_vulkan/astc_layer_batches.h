// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>

namespace Vulkan::Astc {
// A complete upload must start at mip zero and contain each mip exactly once.
// Use the same admission contract for dense and compact staging.
template <typename Mips>
[[nodiscard]] constexpr bool ValidMipSequence(const Mips& mips, std::uint32_t expected) {
    if (!expected || expected > 16 || mips.size() != expected ||
        mips.front().buffer_offset != 0) {
        return false;
    }
    for (std::size_t i = 0; i < mips.size(); ++i) {
        if (mips[i].level != static_cast<decltype(mips[i].level)>(i) ||
            mips[i].buffer_offset % 16 != 0 ||
            (i != 0 && mips[i].buffer_offset <= mips[i - 1].buffer_offset)) {
            return false;
        }
    }
    return true;
}

struct UploadLayerRange {
    std::uint32_t first;
    std::uint32_t count;
    std::uint64_t bytes;
};

// A zero count is the legacy whole-image call. Explicit ranges are only
// representable for complete, equally sized guest array layers.
[[nodiscard]] constexpr std::optional<UploadLayerRange> PlanUploadRange(
    std::uint32_t total, std::uint64_t stride, std::uint64_t guest_bytes,
    std::uint32_t first, std::uint32_t count) {
    if (!total || !guest_bytes || first >= total || (!count && first)) {
        return std::nullopt;
    }
    if (!count) count = total;
    if (count > total - first) return std::nullopt;
    if (first == 0 && count == total) return UploadLayerRange{first, count, guest_bytes};
    if (!stride || stride != guest_bytes / total || guest_bytes % total) {
        return std::nullopt;
    }
    return UploadLayerRange{first, count, stride * count};
}

struct LayerBatchPlan {
    std::uint64_t offset;
    std::uint64_t layer_bytes;
    std::uint64_t mip_offset;
    std::uint32_t layers;
    std::uint32_t batch_layers;

    [[nodiscard]] constexpr std::uint32_t Count(std::uint32_t base) const {
        return (std::min)(batch_layers, layers - base);
    }
    [[nodiscard]] constexpr std::uint64_t Offset(std::uint32_t base) const {
        return offset + layer_bytes * base + mip_offset;
    }
    [[nodiscard]] constexpr std::uint64_t Range(std::uint32_t base) const {
        return layer_bytes * Count(base) - mip_offset;
    }
};

// The existing decoder addresses bytes with uint32 and starts each dispatch at
// layer zero of its storage view. Never widen the descriptor beyond guest data.
[[nodiscard]] constexpr std::optional<LayerBatchPlan> PlanLayers(
    std::uint64_t offset, std::uint64_t payload, std::uint64_t staged,
    std::uint64_t stride, std::uint64_t mip_offset, std::uint32_t layers,
    std::uint64_t max_range, std::uint64_t alignment, std::uint32_t max_z) {
    constexpr auto u64_max = (std::numeric_limits<std::uint64_t>::max)();
    constexpr auto u32_max = (std::numeric_limits<std::uint32_t>::max)();
    if (!layers || !max_z || !alignment || !payload || payload > staged ||
        payload > u32_max || offset > u64_max - payload) {
        return std::nullopt;
    }
    const auto layer_bytes = layers == 1 ? payload : stride;
    if (!layer_bytes || payload / layers != layer_bytes || payload % layers ||
        mip_offset >= layer_bytes || (layer_bytes - mip_offset) % 16 ||
        layer_bytes % 16 || mip_offset % 16 || (offset + mip_offset) % alignment) {
        return std::nullopt;
    }
    max_range = (std::min)(max_range, std::uint64_t{u32_max});
    auto count = (std::min)({std::uint64_t{layers}, std::uint64_t{max_z},
                              (max_range + mip_offset) / layer_bytes});
    if (count < layers) {
        // Every subsequent batch must begin at a legal SSBO offset.
        const auto period = alignment / std::gcd(alignment, layer_bytes);
        count -= count % period;
    }
    if (!count) {
        return std::nullopt;
    }
    return LayerBatchPlan{offset, layer_bytes, mip_offset, layers,
                          static_cast<std::uint32_t>(count)};
}
} // namespace Vulkan::Astc
