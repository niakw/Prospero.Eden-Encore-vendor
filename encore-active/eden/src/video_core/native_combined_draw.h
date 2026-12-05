// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

namespace Tegra {
// NVIDIA NVC797 class methods (byte offsets divided by four).
// OunceVK emits these from TU104 MME for both vkCmdDraw variants.
struct NativeCombinedDraw {
    static constexpr std::uint32_t ControlA = 0x0260 / 4;
    static constexpr std::uint32_t ControlB = 0x0264 / 4;
    static constexpr std::uint32_t IndexFirst = 0x0268 / 4;
    static constexpr std::uint32_t IndexCount = 0x026c / 4;
    static constexpr std::uint32_t VertexFirst = 0x0270 / 4;
    static constexpr std::uint32_t VertexCount = 0x0274 / 4;

    bool valid{};
    bool indexed{};
    std::uint32_t topology{}, first{}, count{}, instances{}, base_vertex{}, base_instance{};

    static constexpr bool IsTrigger(std::uint32_t method) {
        return method == IndexCount || method == VertexCount;
    }
    static constexpr NativeCombinedDraw Decode(
        std::uint32_t method, std::uint32_t control, std::uint32_t instance_count,
        std::uint32_t first, std::uint32_t count,
        std::uint32_t global_vertex, std::uint32_t global_instance) {
        if (!IsTrigger(method)) return {};
        const bool indexed = method == IndexCount;
        const auto topology = control & 15U;
        // Only complete independent draws are implemented. Split primitives,
        // continued IDs and unknown topology require separate state semantics.
        if (topology > 14 || (control & 0x1f0U)) return {};
        const auto base_vertex = (control & (1U << 10)) ? 0U : global_vertex;
        // Nonindexed global vertex-ID offset is not a Vulkan firstVertex.
        // NVK uses zero for this mode; do not silently alias other cases.
        if (!indexed && base_vertex) return {};
        return {true, indexed, topology, first, count,
                (control & (1U << 9)) ? instance_count : 1U,
                base_vertex, (control & (1U << 11)) ? 0U : global_instance};
    }
};
} // namespace Tegra
