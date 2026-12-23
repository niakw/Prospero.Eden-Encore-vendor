// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// Ported from Eglantine #1272 (Lichii #2311 / 118a52ab51):
// cap legacy AMD GCN pipeline workers at two.

#pragma once

#include <algorithm>
#include <cstddef>

#include "common/common_types.h"

namespace Vulkan {

constexpr bool IsAmdLegacyGcnDevice(bool is_amd_driver, bool is_amd, u32 vendor_id,
                                    u32 device_id, bool shader_float16) noexcept {
    const bool is_polaris = vendor_id == 0x1002 &&
                            ((device_id >= 0x67C0 && device_id <= 0x67FF) ||
                             (device_id >= 0x6980 && device_id <= 0x699F) || device_id == 0x6FDF);
    const bool gcn4_or_older = is_amd && !shader_float16;
    return is_amd_driver && (is_polaris || gcn4_or_older);
}

constexpr size_t DriverPipelineWorkerCount(bool broken_parallel_compiling, bool legacy_gcn,
                                           size_t total_workers) noexcept {
    if (broken_parallel_compiling) {
        return 1ULL;
    }
    return legacy_gcn ? (std::min)(total_workers, size_t{2}) : total_workers;
}

} // namespace Vulkan
