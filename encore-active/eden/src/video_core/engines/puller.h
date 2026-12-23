// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include "video_core/native_ampere_macro_state.h"
#include <vector>
#include "common/bit_field.h"
#include "common/common_funcs.h"
#include "common/common_types.h"
#include "video_core/engines/engine_interface.h"

namespace Core {
class System;
}

namespace Tegra {
class MemoryManager;
class DmaPusher;

enum class EngineID {
    NV01_TIMER = 0x0004,
    FERMI_TWOD_A = 0x902D, // 2D Engine
    MAXWELL_B = 0xB197,    // 3D Engine
    KEPLER_COMPUTE_B = 0xB1C0,
    KEPLER_INLINE_TO_MEMORY_B = 0xA140,
    MAXWELL_DMA_COPY_A = 0xB0B5,
};

namespace Control {
struct ChannelState;
}
} // namespace Tegra

namespace VideoCore {
class RasterizerInterface;
}

namespace Tegra::Engines {

class Puller final {
public:
    struct MethodCall {
        u32 method{};
        u32 argument{};
        u32 subchannel{};
        u32 method_count{};

        explicit MethodCall(u32 method_, u32 argument_, u32 subchannel_ = 0, u32 method_count_ = 0)
            : method(method_), argument(argument_), subchannel(subchannel_),
              method_count(method_count_) {}

        [[nodiscard]] bool IsLastCall() const {
            return method_count <= 1;
        }
    };

    enum class FenceOperation : u32 {
        Acquire = 0,
        Increment = 1,
    };

    union FenceAction {
        u32 raw;
        BitField<0, 1, FenceOperation> op;
        BitField<8, 24, u32> syncpoint_id;
    };

    void CallMethod(DmaPusher& dma_pusher, const MethodCall& method_call);
    void CallMultiMethod(DmaPusher& dma_pusher, u32 method, u32 subchannel, const u32* base_start, u32 amount, u32 methods_pending);
    void BindRasterizer(DmaPusher& dma_pusher, VideoCore::RasterizerInterface* rasterizer);
    void CallPullerMethod(DmaPusher& dma_pusher, const MethodCall& method_call);
    void CallEngineMethod(DmaPusher& dma_pusher, const MethodCall& method_call);
    void CallEngineMultiMethod(DmaPusher& dma_pusher, u32 method, u32 subchannel, const u32* base_start, u32 amount, u32 methods_pending);

    // Route the authenticated Ampere engine classes before legacy method
    // masks and Kepler register bounds. The caller rechecks the channel epoch.
    [[nodiscard]] bool UsesAmpereEngine(u32 subchannel) const noexcept {
        if (subchannel >= bound_engines.size()) return false;
        const auto engine = bound_engines[subchannel];
        return engine == static_cast<EngineID>(0xc797) ||
               engine == static_cast<EngineID>(0xc7c0);
    }

    // Native NS2 GPFIFO only: a failed acquire parks the channel without
    // consuming the remaining guest methods. Maxwell/NS1 never parks here.
    [[nodiscard]] bool HasPendingNativeAcquire() const noexcept {
        return pending_native_acquire.has_value();
    }
    [[nodiscard]] bool PendingNativeAcquireHasGpuProducer(
        const DmaPusher& dma_pusher) const;
    [[nodiscard]] bool ResumeNativeAcquire(DmaPusher& dma_pusher);
private:
    static constexpr std::size_t NUM_REGS = 0x800;
    struct Regs {
        static constexpr size_t NUM_REGS = 0x40;

        union {
            struct {
                INSERT_PADDING_WORDS_NOINIT(0x4);
                struct {
                    u32 address_high;
                    u32 address_low;

                    [[nodiscard]] GPUVAddr SemaphoreAddress() const {
                        return static_cast<GPUVAddr>((static_cast<GPUVAddr>(address_high) << 32) |
                                                     address_low);
                    }
                } semaphore_address;

                u32 semaphore_sequence;
                u32 semaphore_trigger;
                INSERT_PADDING_WORDS_NOINIT(0xC);

                // The pusher and the puller share the reference counter, the pusher only has read
                // access
                u32 reference_count;
                INSERT_PADDING_WORDS_NOINIT(0x5);

                u32 semaphore_acquire;
                u32 semaphore_release;
                u32 fence_value;
                FenceAction fence_action;
                INSERT_PADDING_WORDS_NOINIT(0xE2);

                // Puller state
                u32 acquire_mode;
                u32 acquire_source;
                u32 acquire_active;
                u32 acquire_timeout;
                u32 acquire_value;
            };
            std::array<u32, NUM_REGS> reg_array;
        };
    } regs{};

    void ProcessBindMethod(DmaPusher& dma_pusher, const MethodCall& method_call);
    void CallNative3D(DmaPusher& dma_pusher, u32 method,
                      std::span<const u32> values, bool last);
    void CallNativeCompute(DmaPusher& dma_pusher, u32 method,
                           std::span<const u32> values, bool last, u32 subchannel);
    void ProcessNativeComputeQmd(DmaPusher& dma_pusher, u32 method,
                                 u32 argument, u32 subchannel);
    void ProcessNativeComputeQmdAt(DmaPusher& dma_pusher, GPUVAddr address,
                                   u32 argument, u32 subchannel, u32 method);
    void ProcessNativeComputeReportSemaphore(DmaPusher& dma_pusher, u32 control);
    void ProcessNativeComputeInlineQmd(DmaPusher& dma_pusher, u32 subchannel);
    void ProcessFenceActionMethod(DmaPusher& dma_pusher);
    void ProcessSemaphoreAcquire(DmaPusher& dma_pusher);
    void ProcessSemaphoreRelease(DmaPusher& dma_pusher);
    void ProcessNativeSemaphoreExecute(DmaPusher& dma_pusher, u32 control,
                                       bool legacy_trigger = false);
    void ProcessSemaphoreTriggerMethod(DmaPusher& dma_pusher);
    [[nodiscard]] bool ExecuteMethodOnEngine(DmaPusher& dma_pusher, u32 method);

    /// Mapping of command subchannels to their bound engine ids
    struct PendingNativeAcquire {
        GPUVAddr address{};
        u32 value{};
        u32 operation{};
        // A parked guest wait may only resume against the SAME backing page.
        // GMMU VA reuse cannot silently satisfy an old channel's semaphore.
        u64 cpu_address{};
        // Never replay a parked GPFIFO acquire after channel unbind/rebind
        // or process generation reuse, even if the VA/CPU alias still match.
        const void* process{};
        u64 process_generation{};
        u64 channel_generation{};
        // Virtual Host1x counter: no physical RAM alias or buffer-cache flush.
        u64 shim_epoch{};
        u32 shim_id{};
    };
    std::optional<PendingNativeAcquire> pending_native_acquire;
    std::array<EngineID, 8> bound_engines{};
    // One DmaPusher/Puller belongs to one GPU channel: its TU104 MME
    // DRAM and FIFO are private. The 3D and Compute instruction/position
    // banks are instead shared across authenticated channels of ONE
    // process generation, matching the native TSG's macro context.
    Tegra::NativeAmpereMacroState::DataRam native_mme_dram{};
    std::unique_ptr<Tegra::NativeAmpereMacroState> native_3d;
    std::vector<u32> native_parameters;
    u32 native_macro_method{};
    bool native_3d_failed{};
    // Compute has its own TU104 MME code and pending parameter FIFO. It
    // shares QMD dependency state by process via NativeGpuChannelRegistry.
    std::unique_ptr<Tegra::NativeAmpereMacroState> native_compute;
    std::vector<u32> native_compute_parameters;
    // C7C0 exposes ordinary method registers 0x000..0xdff. The maintained
    // Kepler NS1 register file ends at 0xcf7; store only the native upper
    // window here, preserving the legacy Kepler ABI and its bounds.
    static constexpr u32 NativeComputeLegacyEnd = 0xcf8;
    static constexpr u32 NativeComputeRegisterEnd = 0xe00;
    std::array<u32, NativeComputeRegisterEnd - NativeComputeLegacyEnd>
        native_compute_upper_registers{};
    u32 native_compute_macro_method{};
    bool native_compute_failed{};

    enum class GpuSemaphoreOperation {
        AcquireEqual = 0x1,
        WriteLong = 0x2,
        AcquireGequal = 0x4,
        AcquireMask = 0x8,
    };

#define ASSERT_REG_POSITION(field_name, position)                                                  \
    static_assert(offsetof(Regs, field_name) == position * 4, "Field " #field_name " has invalid position")

    ASSERT_REG_POSITION(semaphore_address, 0x4);
    ASSERT_REG_POSITION(semaphore_sequence, 0x6);
    ASSERT_REG_POSITION(semaphore_trigger, 0x7);
    ASSERT_REG_POSITION(reference_count, 0x14);
    ASSERT_REG_POSITION(semaphore_acquire, 0x1A);
    ASSERT_REG_POSITION(semaphore_release, 0x1B);
    ASSERT_REG_POSITION(fence_value, 0x1C);
    ASSERT_REG_POSITION(fence_action, 0x1D);

    ASSERT_REG_POSITION(acquire_mode, 0x100);
    ASSERT_REG_POSITION(acquire_source, 0x101);
    ASSERT_REG_POSITION(acquire_active, 0x102);
    ASSERT_REG_POSITION(acquire_timeout, 0x103);
    ASSERT_REG_POSITION(acquire_value, 0x104);

#undef ASSERT_REG_POSITION
};

} // namespace Tegra::Engines
