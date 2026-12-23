// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// N57: fail-closed preflight before using partially staged Vulkan ASTC layers.
#include <cstdint>
#include <limits>
#include <span>
#include <vector>
#include "video_core/renderer_vulkan/astc_layer_batches.h"
namespace Eden::NS2::Eglantine {
struct AstcMipSlice {
    std::uint64_t buffer_offset{};
    std::uint32_t level{};
};
[[nodiscard]] inline bool PreflightAstcLayerDecode(
    std::uint32_t image_layers, std::uint32_t host_levels,
    std::uint64_t layer_stride, std::uint64_t staged_bytes,
    std::span<const std::uint32_t> layers,
    std::span<const AstcMipSlice> mips) {
    // The pinned PS5 owner does not expose host_level_offset. Reject
    // skipped-mip staging until a full trimmed-mip owner exists.
    if (!Vulkan::Astc::ValidMipSequence(mips, host_levels) ||
        image_layers <= 1 || image_layers > 4096 || layers.empty() ||
        layer_stride == 0 || layer_stride > (std::numeric_limits<std::uint32_t>::max)() ||
        layers.size() > image_layers || layer_stride > staged_bytes / layers.size())
        return false;
    for (std::size_t i = 0; i < layers.size(); ++i) {
        if (layers[i] >= image_layers) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (layers[i] == layers[j]) return false;
    }
    // A dirty layer is published as complete only after every guest mip
    // has been decoded. FullUploadSwizzles supplies ordered level offsets;
    // a missing, repeated, wrapped or unaligned offset must not be recorded.
    for (std::size_t i = 0; i < mips.size(); ++i) {
        const auto offset = mips[i].buffer_offset;
        if (offset >= layer_stride || layer_stride - offset < 16)
            return false;
    }
    return true;
}
} // namespace Eden::NS2::Eglantine
