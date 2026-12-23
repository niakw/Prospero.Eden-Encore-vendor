// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstring>
#include <span>
#include "common/common_types.h"
#include "common/swap.h"

namespace Service::Nvidia::Devices {

// GA10F native Ampere profile: one GPC, six TPCs, two SMs per TPC.
// Keep this shared between characteristics, TPC masks and VSMS_MAPPING.
inline constexpr u32 NativeGpuTpcsPerGpc = 6;
inline constexpr u32 NativeGpuSmsPerTpc = 2;
inline constexpr u32 NativeGpuSubcontextCount = 64;

inline constexpr size_t NativeGpuCharacteristicsSize = 0xd0;
inline constexpr size_t ExtendedNativeGpuCharacteristicsSize = 0xd8;

inline bool ApplyNativeGpuProfile(std::span<u8> characteristics, u32 version) {
    if ((version != 0x807 && version != 0x808) || characteristics.size() < 0x78) {
        return false;
    }
    const u32_le value{version};
    std::memcpy(characteristics.data() + 0x3c, &value, sizeof(value));
    const u32_le secondary{
        characteristics.size() == ExtendedNativeGpuCharacteristicsSize && version == 0x808
            ? 0x806U : version};
    std::memcpy(characteristics.data() + 0x40, &secondary, sizeof(secondary));
    const u16_le channel_level{static_cast<u16>(version == 0x808 ? 0x20 : 0x1d)};
    std::memcpy(characteristics.data() + 0x76, &channel_level, sizeof(channel_level));
    return true;
}

template <size_t Size = NativeGpuCharacteristicsSize>
inline std::array<u8, Size> MakeNativeGpuCharacteristics(
    std::span<const u8, 0xa0> legacy) {
    static_assert(Size == NativeGpuCharacteristicsSize ||
                  Size == ExtendedNativeGpuCharacteristicsSize);
    std::array<u8, Size> result{};
    // The GPU description and engine classes share the legacy prefix. The native
    // SDK consumes signed ioctl interface levels where the legacy ABI has topology.
    std::memcpy(result.data(), legacy.data(), 0x70);
    // This field is at 0x20 in the common legacy-prefix layout. It must
    // agree with the native TPC mask and virtual-SM enumeration; copying
    // Maxwell's two TPCs made the three NVN2 GPU queries contradict.
    const u32_le tpcs_per_gpc{NativeGpuTpcsPerGpc};
    std::memcpy(result.data() + 0x20, &tpcs_per_gpc, sizeof(tpcs_per_gpc));
    // Select the SDK's native control ABI, whose normal mappings support
    // 4 KiB CPU/GPU aliases. Engine execution remains a separate implementation.
    const u32_le native_arch{0x170};
    const u32_le native_impl{0xe};
    std::memcpy(result.data(), &native_arch, sizeof(native_arch));
    std::memcpy(result.data() + 4, &native_impl, sizeof(native_impl));
    // Preserve default profiles for unnegotiated native sessions. Graphics-supervisor
    // sessions select their shader profile independently of the reply size.
    // Both native packet forms advertise the Ampere SM revision
    // expected by NVN2. The optional explicit profile selector may still
    // request 0x807; default 0x807 caused SDK class-table rejection.
    const u32_le native_sm_version{0x808U};
    std::memcpy(result.data() + 0x3c, &native_sm_version, sizeof(native_sm_version));
    // OunceVK 97d70925 nvkmd_nvgpu_native_profile.c validates the
    // observed 0xd8 native wire profile, including independent Q3c/Q40,
    // warp field, GPFIFO identity and the duplicate GPC count. Preserve
    // the older 0xd0 ABI until its own capture proves equivalent fields.
    constexpr u32_le secondary_version{
        Size == ExtendedNativeGpuCharacteristicsSize ? 0x806U : 0x808U};
    std::memcpy(result.data() + 0x40, &secondary_version, sizeof(secondary_version));
    if constexpr (Size == ExtendedNativeGpuCharacteristicsSize) {
        constexpr u32_le warp_count{0x60};
        std::memcpy(result.data() + 0x44, &warp_count, sizeof(warp_count));
        std::memcpy(result.data() + 0x98, result.data() + 0x0c, sizeof(u32_le));
    }
    // Native GA10F does not advertise legacy big-page size/mask values.
    // OunceVK import_as rejects either nonzero field before importing the VM.
    // This changes only the public native capability reply: 4 KiB mappings
    // and the internal address-space geometry remain owned by NVDRV AS.
    constexpr u32_le native_big_page_size{0};
    constexpr u32_le native_big_page_mask{0};
    std::memcpy(result.data() + 0x28, &native_big_page_size, sizeof(native_big_page_size));
    std::memcpy(result.data() + 0x34, &native_big_page_mask, sizeof(native_big_page_mask));
    u64_le flags;
    std::memcpy(&flags, legacy.data() + 0x50, sizeof(flags));
    // Native SDK class enumeration filters 2D/3D/compute/inline/ZBC families
    // with bits 40..44 before selecting context identities from its profile.
    // ZBC is backed by the controller's Set/Query/ActiveSlot handlers.
    // The native SDK gates ModifyKind (AS ioctl 12) on capability bit 34.
    flags = static_cast<u64>(flags) | (1ULL << 8) | (1ULL << 22) | (1ULL << 26) | (1ULL << 34) | (1ULL << 35) | (0x1fULL << 40);
    std::memcpy(result.data() + 0x50, &flags, sizeof(flags));
    // The old 0xA0 response is Maxwell and its class IDs MUST NOT leak
    // into the NS2 0xD0/0xD8 reply. NVN2 creates the actual GR/compute/DMA
    // objects from these IDs. A mismatched class prevents 0xC797 from ever
    // reaching the authenticated GPFIFO puller (Eglantine nx2 comparison).
    constexpr u32_le ampere_3d{0xc797};
    constexpr u32_le ampere_compute{0xc7c0};
    constexpr u32_le ampere_gpfifo{
        Size == ExtendedNativeGpuCharacteristicsSize ? 0xc76fU : 0xc56fU};
    constexpr u32_le ampere_dma{0xc7b5};
    std::memcpy(result.data() + 0x5c, &ampere_3d, sizeof(ampere_3d));
    std::memcpy(result.data() + 0x60, &ampere_compute, sizeof(ampere_compute));
    std::memcpy(result.data() + 0x64, &ampere_gpfifo, sizeof(ampere_gpfifo));
    std::memcpy(result.data() + 0x6c, &ampere_dma, sizeof(ampere_dma));
    constexpr std::array<s16, 9> levels{
        // The extended Q profile has real GET_ENGINE_INFO (0x1f) and
        // CHANNEL_OPEN (0x20) handlers in nvhost_ctrl_gpu.cpp/nvhost_gpu.cpp.
        // OunceVK f5afcd27 rejects lower levels before issuing CHANNEL_OPEN.
        // The Switch 2 SDK bind path also checks these levels for the legacy
        // 0xD0 reply: sdk 0x84f390b0 copies reply+0x70 to adapter+0x14c and
        // reply+0x76 to adapter+0x140; sdk 0x84f39da0 requires >= 0x1f and
        // >= 0x20 before 0x84f39c00 can create the TSG and set [canal+0x48].
        // These are the interface levels, not a promise that every lower
        // optional ioctl or the complete GPU execution path is implemented.
        0x1f, // GPU interface
        0xb,  // TSG: extended channel binding with subcontext identity
        -1,   // GPU debugger device is unavailable
        0x20, // Channel interface
        0x14, // Address space: Remap
        0, 0, 0, 0, // Additional interfaces have not been implemented.
    };
    for (size_t i = 0; i < levels.size(); ++i) {
        const u16_le value{static_cast<u16>(levels[i])};
        std::memcpy(result.data() + 0x70 + i * sizeof(value), &value, sizeof(value));
    }
    const u32_le subcontext_count{NativeGpuSubcontextCount};
    std::memcpy(result.data() + 0xb4, &subcontext_count, sizeof(subcontext_count));
    // GA10F preemption modes: graphics WFI/GFXP at 0xb8, compute WFI/CTA/CILP
    // at 0xbc. The Switch 2 Vulkan driver validates SetPreemptionModes against
    // these fields during vkCreateDevice and aborts channel creation when they
    // are missing. Both 0xd0 and 0xd8 replies carry them; the rest of the tail
    // stays zero-initialised.
    const u32_le graphics_preemption_modes{0x3U}; // WFI | GFXP
    const u32_le compute_preemption_modes{0x7U};  // WFI | CTA | CILP
    std::memcpy(result.data() + 0xb8, &graphics_preemption_modes,
                sizeof(graphics_preemption_modes));
    std::memcpy(result.data() + 0xbc, &compute_preemption_modes,
                sizeof(compute_preemption_modes));
    return result;
}

} // namespace Service::Nvidia::Devices
