#include <chrono>
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: 2022 yuzu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "gpu_failure.h"
#include "common/assert.h"
#include "common/scope_exit.h"
#include "common/logging.h"
#include "common/settings.h"
#include "core/core.h"
#include "video_core/control/channel_state.h"
#include "video_core/dma_pusher.h"
#include "video_core/engines/fermi_2d.h"
#include "video_core/engines/kepler_compute.h"
#include "video_core/engines/kepler_memory.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/engines/maxwell_dma.h"
#include "video_core/engines/puller.h"
#include <span>
#include <string_view>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <atomic>
#include <algorithm>
#include <limits>
#include <cstdio>
#include <stdexcept>
#include <unordered_map>
#include "native_ampere_semaphore.h"
#include "core/hle/service/nvdrv/devices/native_gpu_channel_registry.h"
#include "video_core/gpu.h"
#include "video_core/host1x/host1x.h"
#include "video_core/memory_manager.h"
#include "video_core/rasterizer_interface.h"
#include "video_core/renderer_base.h"
#include "video_core/native_qmd.h"
#include "video_core/native_combined_draw.h"
#ifdef PS5_NATIVE
#include "video_core/native_shader_capture.h"
#endif

namespace Service::Nvidia::Devices {
std::shared_ptr<Tegra::NativeQmdSession>
NativeGpuChannelRegistry::AcquireNativeQmdSession(
    const Tegra::Control::ChannelState* channel) {
    if (!channel) return {};
    const std::scoped_lock lock{mutex};
    const auto owner = channels.find(channel);
    if (owner == channels.end()) return {};
    const auto ticket = owner->second;
    if (!NativeGpuProcessRegistry::Instance().IsCurrent(
            {ticket.process, ticket.generation})) return {};
    const auto existing = qmd_sessions.find(ticket.process);
    if (existing != qmd_sessions.end() &&
        existing->second.generation == ticket.generation)
        return existing->second.session;
    if (existing == qmd_sessions.end() && qmd_sessions.size() >= 256)
        return {};
    // Native QMD sessions are created by authenticated but guest-driven
    // GPU opens. Handle both the session allocation and the map-node
    // allocation: an OOM must not kill the GPU worker or publish an
    // incomplete process epoch. A later valid request can retry.
    try {
        auto session = std::make_shared<Tegra::NativeQmdSession>();
        qmd_sessions[ticket.process] = {ticket.generation, session};
        return session;
    } catch (const std::bad_alloc&) {
        return {};
    }
}
std::shared_ptr<Tegra::NativeAmpereMacroBanks>
NativeGpuChannelRegistry::AcquireNativeMacroBanks(
    const Tegra::Control::ChannelState* channel) {
    if (!channel) return {};
    const std::scoped_lock lock{mutex};
    const auto owner = channels.find(channel);
    if (owner == channels.end()) return {};
    const auto ticket = owner->second;
    if (!NativeGpuProcessRegistry::Instance().IsCurrent(
            {ticket.process, ticket.generation})) return {};
    const auto existing = macro_banks.find(ticket.process);
    if (existing != macro_banks.end() &&
        existing->second.generation == ticket.generation)
        return existing->second.banks;
    if (existing == macro_banks.end() && macro_banks.size() >= 256)
        return {};
    try {
        auto banks = std::make_shared<Tegra::NativeAmpereMacroBanks>();
        macro_banks[ticket.process] = {ticket.generation, banks};
        return banks;
    } catch (const std::bad_alloc&) {
        return {};
    }
}
} // namespace Service::Nvidia::Devices

namespace Tegra::Engines {

namespace {

constexpr u32 Gf100BindClassMask = 0xffff;
constexpr u32 Gf100BindValidMask =  0x1f0000 | Gf100BindClassMask;

using NativeProcessTicket =
    Service::Nvidia::Devices::NativeGpuProcessRegistry::Ticket;

[[nodiscard]] NativeProcessTicket ProcessTicket(
    const Service::Nvidia::Devices::NativeGpuChannelRegistry::Ticket& ticket) {
    return NativeProcessTicket{ticket.process, ticket.generation};
}

template <typename Memory, typename Combine>
[[nodiscard]] bool PublishNativeSemaphoreWord(
    Memory& memory, const NativeProcessTicket& ticket, GPUVAddr address,
    std::optional<GPUVAddr> mirror, bool combined, Combine&& combine) {
    auto& registry =
        Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
    const auto device = memory.GpuToCpuAddress(address, sizeof(u32));
    if (!device || !memory.IsFullyMappedRange(address, sizeof(u32)))
        return false;

    const u32 guest_before = memory.template Read<u32>(address);
    const u32 guest_after = combine(guest_before);

    if (mirror) {
        const auto mirror_device =
            memory.GpuToCpuAddress(*mirror, sizeof(u32));
        if (!mirror_device ||
            !memory.IsFullyMappedRange(*mirror, sizeof(u32)))
            return false;
        const u32 mirror_guest = memory.template Read<u32>(*mirror);
        const auto shadow =
            registry.ReadSemaphoreShadow(ticket, *mirror_device, mirror_guest);
        const u32 logical_before = shadow.value_or(mirror_guest);
        const u32 logical_after = combine(logical_before);

        memory.template Write<u32>(address, guest_after);
        if (registry.IsSemaphoreDirectWord(ticket, *mirror_device)) {
            if (!registry.SetSemaphoreShadow(
                    ticket, *mirror_device, logical_after, mirror_guest))
                return false;
        } else {
            memory.template Write<u32>(*mirror, logical_after);
        }
        // Provenance is published only after the real backend fence callback
        // has committed both guest-visible words successfully.
        registry.RecordGpuSemaphoreValue(
            ticket, address, *device, guest_after);
        registry.RecordGpuSemaphoreValue(
            ticket, *mirror, *mirror_device, logical_after);
        return true;
    }

    const auto shadow =
        registry.ReadSemaphoreShadow(ticket, *device, guest_before);
    const auto direct =
        registry.NoteDirectSemaphoreRelease(ticket, address, *device);
    if (direct ==
        Service::Nvidia::Devices::NativeGpuProcessRegistry::
            SemaphoreDirectResult::OutOfResource)
        return false;

    memory.template Write<u32>(address, guest_after);
    u32 logical_after = guest_after;
    if (combined && shadow &&
        direct ==
            Service::Nvidia::Devices::NativeGpuProcessRegistry::
                SemaphoreDirectResult::Tracked) {
        logical_after = combine(*shadow);
        if (!registry.SetSemaphoreShadow(
                ticket, *device, logical_after, guest_after))
            return false;
    }
    registry.RecordGpuSemaphoreValue(
        ticket, address, *device, logical_after);
    return true;
}

} // Anonymous namespace

void Puller::ProcessBindMethod(DmaPusher& dma_pusher, const MethodCall& method_call) {
    LOG_DEBUG(HW_GPU, "Binding subchannel {} to engine {:#x}", method_call.subchannel, method_call.argument);
    u32 engine = method_call.argument;
    if ((engine & ~Gf100BindClassMask) != 0 && (engine & ~Gf100BindValidMask) == 0) {
        engine &= Gf100BindClassMask;
    }

    const auto engine_id = static_cast<EngineID>(engine);
#ifdef PS5_NATIVE
    // Include Ampere compute even while its native QMD3 execution is not
    // implemented: distinguish an unbound compute queue from a VI2 wait.
    if (engine == 0xc797 || engine == 0xc7c0 || engine == 0xc7b5) {
        static std::atomic<unsigned> native_binds{0};
        const auto n = native_binds.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 24 || (n & (n - 1)) == 0)
            std::fprintf(stderr,
                         "EDEN_NS2_GPU_BIND count=%u cls=%04x sub=%u native=%u\n",
                         n, static_cast<unsigned>(engine),
                         static_cast<unsigned>(method_call.subchannel),
                         static_cast<unsigned>(Service::Nvidia::Devices::
                             NativeGpuChannelRegistry::Instance().IsNative(
                                 &dma_pusher.channel_state)));
    }
#endif
    const auto retire_native_3d = [&] {
        if (bound_engines[method_call.subchannel] == static_cast<EngineID>(0xc797)) {
            Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                .UnbindGraphicsSubchannel(
                    &dma_pusher.channel_state,
                    &dma_pusher.channel_state.payload->maxwell_3d,
                    method_call.subchannel);
        }
    };
    const auto retire_native_compute = [&] {
        if (bound_engines[method_call.subchannel] == static_cast<EngineID>(0xc7c0)) {
            Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                .UnbindComputeSubchannel(
                    &dma_pusher.channel_state,
                    &dma_pusher.channel_state.payload->kepler_compute,
                    method_call.subchannel);
        }
    };
    // Validate native class ownership before changing the effective subchannel
    // binding. A rejected Ampere bind must not poison subsequent dispatch.
    if (engine_id == static_cast<EngineID>(0xc797)) {
        if (!Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            UNIMPLEMENTED_MSG("Ampere 3D class on a non-native GPU channel");
            return;
        }
        // Rebinding a second 3D subchannel of the SAME GPU session must
        // retain its uploaded MME code and DRAM. An invalid execution state
        // cannot be laundered into a healthy one by rebinding the class.
        if (native_3d_failed || native_macro_method) {
            UNIMPLEMENTED_MSG("Native 3D macro channel requires a fresh session");
            return;
        }
        if (!native_3d) {
            const auto banks = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                                   .AcquireNativeMacroBanks(&dma_pusher.channel_state);
            if (!banks)
                dma_pusher.FailNativeSubmission("Native MME process code bank unavailable");
            native_3d = std::make_unique<Tegra::NativeAmpereMacroState>(
                &native_mme_dram, banks->graphics);
        }
        // Register the engine BEFORE exposing the binding to GPFIFO dispatch.
        // Only this authenticated 0xC797 path may opt in to native shader
        // capture; an ordinary Maxwell engine can never inherit its identity.
        if (!Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                 .BindGraphicsEngine(
                     &dma_pusher.channel_state,
                     &dma_pusher.channel_state.payload->maxwell_3d,
                     method_call.subchannel)) {
            UNIMPLEMENTED_MSG("Ampere 3D engine ownership unavailable");
            return;
        }
        retire_native_compute();
        bound_engines[method_call.subchannel] = engine_id;
        dma_pusher.BindSubchannel(&dma_pusher.channel_state.payload->maxwell_3d,
                                  method_call.subchannel, EngineTypes::Maxwell3D);
        return;
    }
    if (engine_id == static_cast<EngineID>(0xc7c0)) {
        // Bind the real native compute class to the existing compute
        // register owner, as on NX2 upstream, WITHOUT running the legacy
        // Maxwell QMD launch: Ampere PCAS at 0xAF has different semantics.
        auto& registry = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
        if (registry.IsNative(&dma_pusher.channel_state) &&
            registry.BindComputeEngine(
                &dma_pusher.channel_state,
                &dma_pusher.channel_state.payload->kepler_compute,
                method_call.subchannel)) {
            retire_native_3d();
            bound_engines[method_call.subchannel] = engine_id;
            dma_pusher.BindSubchannel(
                &dma_pusher.channel_state.payload->kepler_compute,
                method_call.subchannel, EngineTypes::KeplerCompute);
        } else {
            UNIMPLEMENTED_MSG("Ampere compute class on a non-native GPU channel");
        }
        return;
    }
    if (engine_id == static_cast<EngineID>(0xc7b5)) {
        // Upstream uses the same Maxwell DMA method layout for Ampere copy.
        // Restrict it to a live process-generation authenticated native channel.
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            retire_native_3d();
            retire_native_compute();
            bound_engines[method_call.subchannel] = engine_id;
            dma_pusher.BindSubchannel(&dma_pusher.channel_state.payload->maxwell_dma,
                                      method_call.subchannel, EngineTypes::MaxwellDMA);
        } else {
            UNIMPLEMENTED_MSG("Ampere DMA class on a non-native GPU channel");
        }
        return;
    }
    // Preserve the legacy Switch 1 binding behavior outside the guarded
    // native Ampere classes. Rebinding a subchannel must revoke an earlier
    // 0xC797 renderer identity, including if other NS2 subchannels remain.
    retire_native_3d();
    retire_native_compute();
    bound_engines[method_call.subchannel] = engine_id;
#ifdef PS5_NATIVE
    // Switch 2 SET_OBJECT(0) unbinds this subchannel (Lichii/Eglantine).
    // The two native owner retirements above have already revoked graphics
    // and compute generation tickets. Clear the live pusher pointer too:
    // stale methods must not reach the previous engine, while a legitimate
    // unbind must NOT poison the complete GPFIFO submission epoch.
    if (engine == 0 && Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                           .IsNative(&dma_pusher.channel_state)) {
        dma_pusher.BindSubchannel(nullptr, method_call.subchannel, EngineTypes::Nv01Timer);
        return;
    }
#endif
    switch (engine_id) {
    case EngineID::FERMI_TWOD_A:
        dma_pusher.BindSubchannel(&dma_pusher.channel_state.payload->fermi_2d, method_call.subchannel, EngineTypes::Fermi2D);
        break;
    case EngineID::MAXWELL_B:
        dma_pusher.BindSubchannel(&dma_pusher.channel_state.payload->maxwell_3d, method_call.subchannel, EngineTypes::Maxwell3D);
        break;
    case EngineID::KEPLER_COMPUTE_B:
        dma_pusher.BindSubchannel(&dma_pusher.channel_state.payload->kepler_compute, method_call.subchannel, EngineTypes::KeplerCompute);
        break;
    case EngineID::MAXWELL_DMA_COPY_A:
        dma_pusher.BindSubchannel(&dma_pusher.channel_state.payload->maxwell_dma, method_call.subchannel, EngineTypes::MaxwellDMA);
        break;
    case EngineID::KEPLER_INLINE_TO_MEMORY_B:
        dma_pusher.BindSubchannel(&dma_pusher.channel_state.payload->kepler_memory, method_call.subchannel, EngineTypes::KeplerMemory);
        break;
    case EngineID::NV01_TIMER:
        dma_pusher.BindSubchannel(&dma_pusher.channel_state.payload->nv01_timer, method_call.subchannel, EngineTypes::Nv01Timer);
        break;
    default:
        // An unknown class cannot continue dispatching into the previously
        // bound native engine. Drop its live DmaPusher pointer after retiring
        // any Ampere ownership; the null-guarded common DmaPusher refuses
        // subsequent guest methods until a valid bind. Leave legacy NS1's
        // historical binding policy unchanged.
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            dma_pusher.BindSubchannel(nullptr, method_call.subchannel,
                                      EngineTypes::Nv01Timer);
        }
#ifdef PS5_NATIVE
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            // SET_OBJECT itself is a GPU command. A bad native class must
            // retire its GPFIFO even when no later method dereferences the
            // now-unbound subchannel. Do not publish a false completion fence.
            // Report and throw BEFORE ASSERT_MSG; a soft assertion may be
            // configured to stop rather than retire the native worker.
            LOG_ERROR(HW_GPU, "Native GPU SET_OBJECT class {:#x} unsupported", engine);
            dma_pusher.FailNativeSubmission("Native GPFIFO SET_OBJECT class unsupported");
        }
#endif
        UNIMPLEMENTED_MSG("Unimplemented engine {:04X}", engine_id);
        break;
    }
}

void Puller::ProcessFenceActionMethod(DmaPusher& dma_pusher) {
    switch (regs.fence_action.op) {
    case Puller::FenceOperation::Acquire:
        // No native syncpoint wait is scheduled here. Releasing rasterizer
        // fences is not equivalent to an ACQUIRE, and returning would
        // acknowledge guest GPU work that is still blocked.
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            dma_pusher.FailNativeSubmission("Native GPFIFO FENCE_ACTION acquire unsupported");
        }
        // A completed host syncpoint is an already-retired dependency.
        // Draining every Vulkan fence again only serializes unrelated work.
        // Keep the historical full drain for an unresolved Maxwell/NS1
        // acquire; native NS2 was rejected above and retains its own parking
        // contract.
        {
            auto& syncpoints = dma_pusher.system.Host1x().GetSyncpointManager();
            const u32 syncpoint_id =
                static_cast<u32>(regs.fence_action.syncpoint_id.Value());
            if (!syncpoints.IsReadyHost(syncpoint_id, regs.fence_value)) {
                dma_pusher.rasterizer->ReleaseFences();
            }
        }
        break;
    case Puller::FenceOperation::Increment:
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            // OunceVK treats "producer target reached, GPU marker stale" as a
            // fatal completion mismatch. Require the Vulkan backend's strict
            // non-stubbed retirement fence for every Ampere increment.
            if (!dma_pusher.rasterizer->SignalNativeSyncPoint(
                    regs.fence_action.syncpoint_id)) {
                dma_pusher.FailNativeSubmission(
                    "Native GPFIFO syncpoint has no strict renderer fence");
            }
            break;
        }
        dma_pusher.rasterizer->SignalSyncPoint(regs.fence_action.syncpoint_id);
        break;
    default:
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            dma_pusher.FailNativeSubmission("Native GPFIFO FENCE_ACTION operation unsupported");
        }
        UNIMPLEMENTED_MSG("Unimplemented operation {}", regs.fence_action.op.Value());
        break;
    }
}

void Puller::ProcessSemaphoreTriggerMethod(DmaPusher& dma_pusher) {
    const auto semaphoreOperationMask = 0xF;
    const auto op = GpuSemaphoreOperation(regs.semaphore_trigger & semaphoreOperationMask);
    if (op == GpuSemaphoreOperation::WriteLong) {
        const GPUVAddr sequence_address{regs.semaphore_address.SemaphoreAddress()};
        const u32 payload = regs.semaphore_sequence;
        // Ampere RELEASE_SIZE (bit 24) is a one-word SEMAPHORED release.
        // The legacy HasTimeout report writes payload+timestamp (16 bytes)
        // and clobbers adjacent tightly packed NVN2 semaphore words.
        const bool native_one_word =
            dma_pusher.memory_manager.UsesNativeTiling() &&
            (regs.semaphore_trigger & (1U << 24)) != 0;
        const auto properties =
            native_one_word ? VideoCommon::QueryPropertiesFlags::IsAFence
                            : VideoCommon::QueryPropertiesFlags::HasTimeout;
        dma_pusher.rasterizer->Query(sequence_address, VideoCommon::QueryType::Payload,
                                     properties, payload, 0);
    } else {
        do {
            const u32 word = dma_pusher.memory_manager.Read<u32>(regs.semaphore_address.SemaphoreAddress());
            regs.acquire_source = true;
            regs.acquire_value = regs.semaphore_sequence;
            if (op == GpuSemaphoreOperation::AcquireEqual) {
                regs.acquire_active = true;
                regs.acquire_mode = false;
                if (word != regs.acquire_value) {
                    dma_pusher.rasterizer->ReleaseFences();
                    continue;
                }
            } else if (op == GpuSemaphoreOperation::AcquireGequal) {
                regs.acquire_active = true;
                regs.acquire_mode = true;
                if (word < regs.acquire_value) {
                    dma_pusher.rasterizer->ReleaseFences();
                    continue;
                }
            } else if (op == GpuSemaphoreOperation::AcquireMask) {
                if (word && regs.semaphore_sequence == 0) {
                    dma_pusher.rasterizer->ReleaseFences();
                    continue;
                }
            } else {
                LOG_ERROR(HW_GPU, "Invalid semaphore operation");
            }
        } while (false);
    }
}

void Puller::ProcessSemaphoreRelease(DmaPusher& dma_pusher) {
    const GPUVAddr sequence_address{regs.semaphore_address.SemaphoreAddress()};
    const u32 payload = regs.semaphore_release;
    dma_pusher.rasterizer->Query(sequence_address, VideoCommon::QueryType::Payload, VideoCommon::QueryPropertiesFlags::IsAFence, payload, 0);
}

// A GPU semaphore may still be resident only in Vulkan's buffer cache.
// Both first acquire and scheduler retries must observe the same coherent
// guest word. Do not demand a CPU alias for the GPU-only RELEASE path.
struct CoherentNativeSemaphoreValue {
    u32 value{};
    u64 cpu_address{};
    bool gpu_produced{};
};

static CoherentNativeSemaphoreValue ReadCoherentNativeSemaphore(
    DmaPusher& dma_pusher, GPUVAddr address) {
    const auto cpu_address =
        dma_pusher.memory_manager.GpuToCpuAddress(address, sizeof(u32));
    if (!cpu_address) {
        dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: unmapped acquire address");
    }
    if (dma_pusher.rasterizer->MustFlushRegion(
            *cpu_address, sizeof(u32), VideoCommon::CacheType::BufferCache)) {
        dma_pusher.rasterizer->FlushRegion(
            *cpu_address, sizeof(u32), VideoCommon::CacheType::BufferCache);
    }
    u32 observed = dma_pusher.memory_manager.Read<u32>(address);
    // A guest can change the GMMU backing while a CPU-side flush/read is
    // underway. Never accept a value fetched from an unstable physical page.
    const auto after = dma_pusher.memory_manager.GpuToCpuAddress(
        address, sizeof(u32));
    if (!after || *after != *cpu_address) {
        dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: acquire page remapped during read");
    }
    bool gpu_produced = false;
    const auto channel_ticket =
        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
            .CaptureTicket(&dma_pusher.channel_state);
    if (!channel_ticket) {
        dma_pusher.FailNativeSubmission(
            "Ampere SEM_EXECUTE: acquire process epoch unavailable");
    }
    auto& process_registry =
        Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
    const auto process_ticket = ProcessTicket(*channel_ticket);
    if (const auto shadow =
            process_registry.ReadSemaphoreShadow(
                process_ticket, *cpu_address, observed)) {
        observed = *shadow;
    }
    gpu_produced = process_registry.IsGpuProducedSemaphoreValue(
        process_ticket, address, *cpu_address, observed);
    return {observed, *cpu_address, gpu_produced};
}

// A suspended Ampere acquire is CPU-blocked only when no real backend GPU
// release for the same process/page/word is already in flight. This is the
// generic distinction VI2 needs between "Present must return so the CPU can
// release it" and GPU->GPU channel dependencies.
// The advertised shim is a read-only GPU virtual aperture, not a GMMU
// allocation. Recognize padding as well so it cannot fall through to RAM.
static bool NativeShimContains(const DmaPusher& pusher, GPUVAddr address) {
    const auto base = pusher.memory_manager.GetNativeSyncpointShim();
    const auto stride = pusher.memory_manager.GetNativeSyncpointShimStride();
    return base != 0 && stride >= sizeof(u32) && address >= base &&
           (address - base) / stride < Tegra::Host1x::SyncpointManager::NativeSyncpointCount;
}

static std::optional<u32> NativeShimId(const DmaPusher& pusher, GPUVAddr address) {
    if (!NativeShimContains(pusher, address)) return {};
    const auto offset = address - pusher.memory_manager.GetNativeSyncpointShim();
    const auto stride = pusher.memory_manager.GetNativeSyncpointShimStride();
    if (offset % stride != 0) return {};
    return static_cast<u32>(offset / stride);
}

#ifdef PS5_NATIVE
static void LogNativeAcquirePark(u64 address, u32 value, u32 operation,
                                 u32 observed, bool shim) {
    static std::atomic<u32> parks{};
    const auto n = parks.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 16 || (n & (n - 1)) == 0)
        std::fprintf(stderr,
            "EDEN_NS2_ACQUIRE_PARK count=%u addr=0x%llx want=%u seen=%u op=%u shim=%u\n",
            n, static_cast<unsigned long long>(address), value, observed,
            operation, shim ? 1U : 0U);
}
#endif

bool Puller::PendingNativeAcquireHasGpuProducer(
    const DmaPusher& dma_pusher) const {
    if (!pending_native_acquire) return false;
    const auto& pending = *pending_native_acquire;
    const auto ticket =
        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
            .CaptureTicket(&dma_pusher.channel_state);
    if (!ticket || ticket->process != pending.process ||
        ticket->generation != pending.process_generation ||
        ticket->channel_generation != pending.channel_generation)
        return false;
    if (pending.shim_epoch) {
        // Display releases can depend on the VI2 caller returning to Present.
        // Do not block that caller on a presumed in-flight producer.
        return dma_pusher.system.Host1x().GetSyncpointManager()
            .HasPendingGpuRetirement(pending.shim_id);
    }
    return Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance()
        .HasPendingGpuSemaphoreRelease(
            ProcessTicket(*ticket), pending.address, pending.cpu_address);
}

// Called only by the native GPFIFO scheduler when a parked submission is
// reconsidered; this never busy-waits and never fabricates a semaphore write.
bool Puller::ResumeNativeAcquire(DmaPusher& dma_pusher) {
    if (!pending_native_acquire) {
        return true;
    }
    // ShutdownMainProcess marks the system down before joining the GPU worker.
    // A parked acquire must therefore stop polling before any Vulkan fence
    // drain/readback can strand that join.
    if (dma_pusher.system.IsShuttingDown() || !dma_pusher.system.IsPoweredOn()) {
        return false;
    }
    const auto& pending = *pending_native_acquire;
    auto& registry = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
    const auto ticket = registry.CaptureTicket(&dma_pusher.channel_state);
    if (!ticket || !pending.process ||
        ticket->process != pending.process ||
        ticket->generation != pending.process_generation ||
        ticket->channel_generation != pending.channel_generation ||
        !registry.IsCurrent(&dma_pusher.channel_state, *ticket)) {
        dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: parked acquire channel epoch retired");
    }
    if (pending.shim_epoch) {
        const auto id = NativeShimId(dma_pusher, pending.address);
        auto& counters = dma_pusher.system.Host1x().GetSyncpointManager();
        if (!id || *id != pending.shim_id ||
            counters.GetNativeShimEpoch(*id) != pending.shim_epoch) {
            dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: parked shim reservation retired");
        }
        const u32 observed = counters.GetNativeRetiredShimValue(*id);
        if (counters.GetNativeShimEpoch(*id) != pending.shim_epoch)
            dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: shim reservation changed during read");
        const auto ready = NativeSemaphore::AcquireReady(pending.operation, observed, pending.value);
        if (!ready) dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: invalid shim acquire");
        if (!*ready) return false;
        dma_pusher.NoteNativeAcquireResolved(false);
        pending_native_acquire.reset();
        return true;
    }
    const auto cpu_before = dma_pusher.memory_manager.GpuToCpuAddress(
        pending.address, sizeof(u32));
    if (!cpu_before || *cpu_before != pending.cpu_address) {
        dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: parked acquire backing remapped");
    }
    auto& process_registry =
        Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
    const auto process_ticket = ProcessTicket(*ticket);
    if (process_registry.ConsumeSemaphoreWaiterLatch(
            process_ticket, &dma_pusher.channel_state,
            ticket->channel_generation, pending.address,
            pending.cpu_address)) {
        // A real GPU fence published the exact waited value even if another
        // release advanced the guest word before this channel was rescheduled.
        dma_pusher.NoteNativeAcquireResolved(true);
        pending_native_acquire.reset();
        return true;
    }
    // Native RELEASE callbacks already retire on the fence manager's GPU
    // fence thread. Do not synchronously drain every outstanding fence while
    // polling a parked acquire: the exact semaphore read below stays coherent,
    // and an unfinished release simply leaves this channel parked.
    const auto observed = ReadCoherentNativeSemaphore(dma_pusher, pending.address);
    if (observed.cpu_address != pending.cpu_address) {
        dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: parked acquire backing changed");
    }
    const auto ready = NativeSemaphore::AcquireReady(
        pending.operation, observed.value, pending.value);
    if (!ready) {
        dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: invalid parked operation");
    }
    if (!*ready) {
        return false;
    }
    process_registry.RemoveSemaphoreWaiter(
        process_ticket, &dma_pusher.channel_state,
        ticket->channel_generation);
    // CPU and GPU semaphore producers may both fill command lists after
    // submission. The fence authenticates the release, not the old image:
    // invalidate unread snapshots before this parked channel resumes.
    dma_pusher.NoteNativeAcquireResolved(observed.gpu_produced);
    pending_native_acquire.reset();
    return true;
}

// One release contract for C797 SEM_EXECUTE, C7C0 report semaphore and
// QMD3 completion. Every native write requires a real backend fence.
// One reservation per queued release, even if std::function is copied.
// Claim transfers the cleanup to the existing retirement callback. Cancel
// only consumes an unclaimed reservation; dropping the final callback copy
// on shutdown also cancels it, without touching guest memory.
struct NativeSemaphoreReleaseLease {
    const NativeProcessTicket ticket;
    const GPUVAddr address;
    const u64 device;
    std::atomic<bool> owned{true};

    NativeSemaphoreReleaseLease(NativeProcessTicket t, GPUVAddr a, u64 d)
        : ticket{t}, address{a}, device{d} {}
    ~NativeSemaphoreReleaseLease() { Cancel(); }

    [[nodiscard]] bool Claim() noexcept {
        return owned.exchange(false, std::memory_order_acq_rel);
    }

    void Cancel() {
        if (Claim()) {
            Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance()
                .EndGpuSemaphoreRelease(ticket, address, device);
        }
    }
};

template <typename Completion>
[[nodiscard]] static bool QueueNativeSemaphoreRelease(
    DmaPusher& pusher, NativeProcessTicket ticket, GPUVAddr address, u64 device,
    Completion&& body) {
    // The caller has already registered the producer. Cover allocation
    // failure before ownership can be handed to the shared callback.
    bool transferred = false;
    SCOPE_EXIT {
        if (!transferred) {
            Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance()
                .EndGpuSemaphoreRelease(ticket, address, device);
        }
    };
    auto lease = std::make_shared<NativeSemaphoreReleaseLease>(ticket, address, device);
    transferred = true;
    try {
        std::function<void()> completion =
            [lease, body = std::forward<Completion>(body)]() mutable {
                if (lease->Claim()) {
                    body();
                }
            };
        const bool accepted = pusher.rasterizer &&
            pusher.rasterizer->SignalNativeFence(std::move(completion));
        if (!accepted) {
            lease->Cancel();
        }
        return accepted;
    } catch (...) {
        // The backend may already own a callback copy. Cancel the shared
        // lease, not an independent counter; a claimed callback retains its
        // own cleanup and a cancelled callback cannot write guest memory.
        lease->Cancel();
        throw;
    }
}

// 0xC797 Ampere host SEM_EXECUTE (0x1b) uses registers 0x17/0x18
// for the address and 0x19 for payload. Never send the method argument
// through the Maxwell/NS1 semaphore-release path as a fake payload.
void Puller::ProcessNativeSemaphoreExecute(DmaPusher& dma_pusher, u32 control,
                                           bool legacy_trigger) {
    // C76F exposes BOTH SEMAPHORED (0x7) and SEM_EXECUTE (0x1b).
    // Keep their register banks independent; both use the same coherent
    // wait/retirement owner, not the NS1 synchronous trigger fallback.
    const auto legacy_operation = legacy_trigger
        ? NativeSemaphore::DecodeLegacyControl(control) : std::optional<u32>{};
    if (legacy_trigger && !legacy_operation) {
        char detail[96];
        std::snprintf(detail, sizeof(detail),
                      "Ampere SEMAPHORED: unsupported control=0x%x", control);
        dma_pusher.FailNativeSubmission(detail);
    }
    const GPUVAddr address = legacy_trigger
        ? NativeSemaphore::LegacyAddress(regs.reg_array[4], regs.reg_array[5])
        : NativeSemaphore::Address(regs.reg_array[0x18], regs.reg_array[0x17]);
    const u32 value = regs.reg_array[legacy_trigger ? 6 : 0x19];
    const u32 operation = legacy_trigger ? *legacy_operation : control & 7U;
    const bool legacy_16byte = legacy_trigger &&
        NativeSemaphore::IsLegacyRelease16Byte(control);
    const size_t access_size = legacy_16byte ? 16U : sizeof(u32);
    if (NativeShimContains(dma_pusher, address)) {
        const auto id = NativeShimId(dma_pusher, address);
        if (!id || !NativeSemaphore::AcquireReady(operation, 0, value).has_value())
            dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: invalid or writable shim access");
        auto& registry = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
        const auto ticket = registry.CaptureTicket(&dma_pusher.channel_state);
        if (!ticket || !registry.IsCurrent(&dma_pusher.channel_state, *ticket))
            dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: shim channel epoch retired");
        auto& counters = dma_pusher.system.Host1x().GetSyncpointManager();
        const auto epoch = counters.GetNativeShimEpoch(*id);
        if (!(epoch & 1U)) {
            char detail[256];
            std::snprintf(detail, sizeof(detail),
                          "Ampere SEM_EXECUTE: shim counter not reserved "
                          "address=0x%llx id=0x%x epoch=0x%llx operation=0x%x control=0x%x "
                          "shim=0x%llx stride=0x%x",
                          static_cast<unsigned long long>(address), *id,
                          static_cast<unsigned long long>(epoch), operation, control,
                          static_cast<unsigned long long>(
                              dma_pusher.memory_manager.GetNativeSyncpointShim()),
                          static_cast<unsigned>(dma_pusher.memory_manager.GetNativeSyncpointShimStride()));
            dma_pusher.FailNativeSubmission(detail);
        }
        const u32 observed = counters.GetNativeRetiredShimValue(*id);
        if (counters.GetNativeShimEpoch(*id) != epoch)
            dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: shim reservation changed during read");
        if (*NativeSemaphore::AcquireReady(operation, observed, value)) {
            dma_pusher.NoteNativeAcquireResolved(false);
        } else {
#ifdef PS5_NATIVE
            LogNativeAcquirePark(address, value, operation, observed, true);
#endif
            pending_native_acquire = PendingNativeAcquire{
                address, value, operation, 0, ticket->process, ticket->generation,
                ticket->channel_generation, epoch, *id};
        }
        return;
    }
    // A valid 49-bit number is not necessarily a mapped GMMU word. Do not
    // queue a RELEASE or acknowledge a pending ACQUIRE against a freed VA.
    // A 16-byte release needs its full payload/timestamp span resident and
    // inside the 49-bit GMMU range. GPU-only pages are allowed: this checks
    // GMMU residency, not a CPU alias.
    constexpr u64 native_limit = u64{1} << 49;
    const bool address_admissible =
        NativeSemaphore::IsAddressAdmissible(address) &&
        access_size <= native_limit - address;
    if (!address_admissible ||
        !dma_pusher.memory_manager.IsFullyMappedRange(address, access_size)) {
        char detail[192];
        std::snprintf(detail, sizeof(detail),
                      "Ampere SEM_EXECUTE: invalid/unmapped GPU address=0x%llx method=0x%x control=0x%x shim=0x%llx stride=0x%x",
                      static_cast<unsigned long long>(address), legacy_trigger ? 7U : 0x1bU,
                      control, static_cast<unsigned long long>(dma_pusher.memory_manager.GetNativeSyncpointShim()),
                      static_cast<unsigned>(dma_pusher.memory_manager.GetNativeSyncpointShimStride()));
        dma_pusher.FailNativeSubmission(detail);
    }
    if (operation == 1) { // RELEASE: schedule a genuine GPU fence write.
        // QueryCacheBase::CounterReport needs a CPU backing address to
        // enqueue the deferred Vulkan fence write. A resident GMMU span
        // alone is insufficient: without an alias that owner silently
        // drops the report. Fail the native channel instead of pretending
        // a guest semaphore RELEASE was submitted.
        if (!dma_pusher.memory_manager.GpuToCpuAddress(address, access_size)) {
            dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: release has no CPU backing");
        }
        // QueryCacheBase retains a raw CPU pointer until fence retirement.
        // That pointer can belong to a NEW process after an NVMap/GMMU
        // rebinding. Native Ampere releases must instead authenticate both
        // the captured channel epoch and the original CPU backing AFTER
        // Vulkan retirement, as the maintained QMD3 completion owner does.
        auto& registry = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
        const auto ticket = registry.CaptureTicket(&dma_pusher.channel_state);
        const auto* const backing = dma_pusher.memory_manager.GetPointer(address);
        const auto* const timestamp_backing = legacy_16byte
            ? dma_pusher.memory_manager.GetPointer(address + sizeof(u64)) : nullptr;
        if (!ticket || !ticket->process || !ticket->generation ||
            !ticket->channel_generation || !backing ||
            (legacy_16byte && !timestamp_backing)) {
            dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: release owner unavailable");
        }
        const auto* const channel = &dma_pusher.channel_state;
        auto* const memory = &dma_pusher.memory_manager;
        const auto process_ticket = ProcessTicket(*ticket);
        const auto mirror =
            Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance()
                .SemaphoreMirrorAddress(process_ticket, address);
        const auto* const mirror_backing =
            mirror ? dma_pusher.memory_manager.GetPointer(*mirror) : nullptr;
        if (mirror &&
            (!dma_pusher.memory_manager.IsFullyMappedRange(
                 *mirror, sizeof(u32)) ||
             !mirror_backing)) {
            dma_pusher.FailNativeSubmission(
                "Ampere SEM_EXECUTE: semaphore mirror backing unavailable");
        }
        auto& process_registry =
            Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
        const auto release_device =
            dma_pusher.memory_manager.GpuToCpuAddress(address, access_size);
        if (!release_device ||
            !process_registry.BeginGpuSemaphoreRelease(
                process_ticket, address, *release_device)) {
            dma_pusher.FailNativeSubmission(
                "Ampere SEM_EXECUTE: GPU producer provenance unavailable");
        }
        if (!QueueNativeSemaphoreRelease(dma_pusher, process_ticket, address, *release_device,
            [channel, memory, ticket = *ticket, process_ticket, address,
             value, backing, timestamp_backing, mirror, mirror_backing,
             legacy_16byte, access_size, core = &dma_pusher.system,
             release_device = *release_device] {
                auto& process_registry =
                    Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
                SCOPE_EXIT {
                    process_registry.EndGpuSemaphoreRelease(
                        process_ticket, address, release_device);
                };
                try {
                    auto& current =
                        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
                    // Retired channels are not permitted to publish a
                    // completion into the replacement process's guest RAM.
                    if (!current.IsCurrent(channel, ticket)) return;
                    if (!memory->IsFullyMappedRange(address, access_size) ||
                        memory->GetPointer(address) != backing ||
                        (legacy_16byte &&
                         memory->GetPointer(address + sizeof(u64)) !=
                             timestamp_backing) ||
                        (mirror &&
                         (!memory->IsFullyMappedRange(*mirror, sizeof(u32)) ||
                          memory->GetPointer(*mirror) != mirror_backing))) {
                        throw std::runtime_error(
                            "Ampere SEM_EXECUTE: release backing changed after GPU submit");
                    }
                    if (legacy_16byte) {
                        // C76F 16-byte release: timestamp u64 at +8, then the
                        // payload u64 at +0 (high word cleared), matching the
                        // validated HasTimeout layout and Turing ordering.
                        const u64 timestamp = core->GPU().GetTicks();
                        memory->Write<u64>(address + sizeof(u64), timestamp);
                        memory->Write<u64>(address, static_cast<u64>(value));
                    }
                    if (!PublishNativeSemaphoreWord(
                            *memory, process_ticket, address, mirror, false,
                            [value](u32) { return value; })) {
                        throw std::runtime_error(
                            "Ampere SEM_EXECUTE: semaphore mirror publication failed");
                    }
                } catch (...) {
                    auto failure = std::current_exception();
                    Eden::RecordGpuFailure(failure);
                    Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                        .ReportFault(channel);
                }
            })) {
            dma_pusher.FailNativeSubmission(
                "Ampere SEM_EXECUTE requires strict Vulkan retirement");
        }
        return;
    }
    // Invalid native controls must not flush unrelated GPU work before
    // rejection. Only 0 and 2..5 are acquire comparisons (1 is release).
    // Reject 6/7 before ReleaseFences or any coherent guest read.
    if (operation > 5U) {
        dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: unknown acquire operation");
    }
    // A pending acquire requires suspending the GPFIFO channel. The
    // existing Maxwell busy loop must NEVER run on Ampere's 0x1a method,
    // which is instead SEM_PAYLOAD_HI. An unresolved compare must not
    // advance subsequent guest commands as if a release had occurred.
    //
    // Strict native RELEASE writes retire asynchronously on a real backend
    // fence. Forcing ReleaseFences() here serialized the GPU worker on the
    // entire fence queue and could leave ShutdownMainProcess blocked in
    // gpu_thread.Stop(). Read only the exact coherent semaphore; if its
    // producer has not retired yet, park this channel and run other queues.
    const auto acquire_ticket =
        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
            .CaptureTicket(&dma_pusher.channel_state);
    const auto acquire_device =
        dma_pusher.memory_manager.GpuToCpuAddress(address, sizeof(u32));
    if (!acquire_ticket || !acquire_ticket->process ||
        !acquire_ticket->generation || !acquire_ticket->channel_generation ||
        !acquire_device) {
        dma_pusher.FailNativeSubmission(
            "Ampere SEM_EXECUTE: acquire waiter owner unavailable");
    }
    auto& acquire_registry =
        Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
    const auto acquire_process_ticket = ProcessTicket(*acquire_ticket);
    if (!acquire_registry.RegisterSemaphoreWaiter(
            acquire_process_ticket, &dma_pusher.channel_state,
            acquire_ticket->channel_generation, address, *acquire_device,
            value, operation)) {
        dma_pusher.FailNativeSubmission(
            "Ampere SEM_EXECUTE: semaphore waiter table unavailable");
    }
    // A waiter is owned by this command until it is transferred to the
    // parked acquire. Coherent reads/flushes may throw before that transfer.
    bool keep_waiter = false;
    SCOPE_EXIT {
        if (!keep_waiter) {
            acquire_registry.RemoveSemaphoreWaiter(
                acquire_process_ticket, &dma_pusher.channel_state,
                acquire_ticket->channel_generation);
        }
    };
    const auto observed = ReadCoherentNativeSemaphore(dma_pusher, address);
    if (observed.cpu_address != *acquire_device) {
        dma_pusher.FailNativeSubmission(
            "Ampere SEM_EXECUTE: acquire backing changed during waiter registration");
    }
    const auto ready = NativeSemaphore::AcquireReady(
        operation, observed.value, value);
    if (!ready) {
        dma_pusher.FailNativeSubmission("Ampere SEM_EXECUTE: unknown acquire operation");
    }
    if (!*ready) {
        // Do not advance past an unfulfilled GPU wait. DMA retains the
        // current command cursor and the scheduler can run other channels.
#ifdef PS5_NATIVE
        LogNativeAcquirePark(address, value, operation, observed.value, false);
#endif
        pending_native_acquire = PendingNativeAcquire{
            address, value, operation, observed.cpu_address,
            acquire_ticket->process, acquire_ticket->generation,
            acquire_ticket->channel_generation};
        keep_waiter = true;
        return;
    }
    // Even an acquire already satisfied when parsed can separate a command
    // list submitted before CPU or GPU filled its later words. Invalidate
    // the old snapshot regardless of semaphore producer provenance.
    dma_pusher.NoteNativeAcquireResolved(observed.gpu_produced);
}

void Puller::ProcessSemaphoreAcquire(DmaPusher& dma_pusher) {
    u32 word = dma_pusher.memory_manager.Read<u32>(regs.semaphore_address.SemaphoreAddress());
    const auto value = regs.semaphore_acquire;
#ifdef PS5_NATIVE
    // On a failed graphics worker, a stale GPU semaphore can never progress.
    // Sample failure once per 64 unsuccessful polls, starting with the first.
    unsigned acquire_polls = 0;
#endif
    while (word != value && !dma_pusher.system.IsShuttingDown()) {
#ifdef PS5_NATIVE
        if ((acquire_polls++ & 63u) == 0u) {
            if (auto failure = ::Eden::PeekGpuFailure())
                std::rethrow_exception(failure);
        }
#endif
        regs.acquire_active = true;
        regs.acquire_value = value;
        dma_pusher.rasterizer->ReleaseFences();
        word = dma_pusher.memory_manager.Read<u32>(regs.semaphore_address.SemaphoreAddress());
        // TODO(kemathe73) figure out how to do the acquire_timeout
        regs.acquire_mode = false;
        regs.acquire_source = false;
    }
}

/// Calls a GPU puller method.
void Puller::CallPullerMethod(DmaPusher& dma_pusher, const MethodCall& method_call) {
    regs.reg_array[method_call.method] = method_call.argument;
    const auto method = static_cast<BufferMethods>(method_call.method);
    // Ampere C76F host SEM_ADDR_LO/HI and SEM_PAYLOAD_LO are ordinary
    // register writes (byte methods 0x5c/0x60/0x64, word methods 0x17..0x19).
    // SEM_EXECUTE (0x1b) consumes these stored words; treating them as
    // unsupported host methods prevents the semaphore from ever executing.
    // Lichii stores these words before its legacy default log. Admit only
    // these three verified state writes on authenticated native channels.
    if (method_call.method >= 0x17 && method_call.method <= 0x19 &&
        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
            &dma_pusher.channel_state)) {
        return;
    }
    // A native GPFIFO must not finish a command it only logged as
    // unimplemented. NS1 retains the historical Maxwell puller policy.
    const auto reject_unsupported_native = [&] {
        // Guest-method admission is portable. Linux must reproduce the
        // same invalid native packet as PS5, not silently consume it.
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            std::array<char, 112> detail{};
            std::snprintf(detail.data(), detail.size(),
                          "Native GPFIFO puller method unsupported: method=0x%x sub=%u",
                          static_cast<unsigned>(method_call.method),
                          static_cast<unsigned>(method_call.subchannel));
            dma_pusher.FailNativeSubmission(detail.data());
        }
    };

    switch (method) {
    case BufferMethods::BindObject: {
        ProcessBindMethod(dma_pusher, method_call);
        break;
    }
    case BufferMethods::Nop:
    case BufferMethods::SemaphoreAddressHigh:
    case BufferMethods::SemaphoreAddressLow:
    case BufferMethods::SemaphoreSequencePayload:
    case BufferMethods::SyncpointPayload:
    case BufferMethods::WrcacheFlush:
        break;
    case BufferMethods::RefCnt:
        dma_pusher.rasterizer->SignalReference();
        break;
    case BufferMethods::SyncpointOperation:
        ProcessFenceActionMethod(dma_pusher);
        break;
    case BufferMethods::WaitForIdle:
        dma_pusher.rasterizer->WaitForIdle();
        break;
    case BufferMethods::SemaphoreOperation: {
        // A native channel can issue the C76F legacy-format semaphore
        // as well as SEM_EXECUTE. Never use the NS1 non-parking wait path.
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                .IsNative(&dma_pusher.channel_state))
            ProcessNativeSemaphoreExecute(dma_pusher, method_call.argument, true);
        else
            ProcessSemaphoreTriggerMethod(dma_pusher);
        break;
    }
    case BufferMethods::NonStallInterrupt: {
        LOG_ERROR(HW_GPU, "Special puller engine method NonStallInterrupt not implemented");
        reject_unsupported_native();
        break;
    }
    case BufferMethods::MemOpA: {
        // C76F MEM_OP_A carries the low address and cancel controls for a
        // following MEM_OP_C/D. It has no immediate effect of its own; the
        // cache and TLB maintenance runs when MEM_OP_D is executed.
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            break;
        }
        LOG_ERROR(HW_GPU, "Memory Operation A");
        reject_unsupported_native();
        break;
    }
    case BufferMethods::MemOpB: {
        // Implement this better.
        dma_pusher.rasterizer->InvalidateGPUCache();
        break;
    }
    case BufferMethods::MemOpC:
    case BufferMethods::MemOpD: {
        if (!Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            LOG_ERROR(HW_GPU, "Memory Operation C,D");
            break;
        }
        // C76F MEM_OP_C stores the MEMBAR type and TLB invalidate controls;
        // MEM_OP_D executes the operation selected in bits 31:27. The
        // emulator owns no guest-visible GPU L2 or TLB, so every documented
        // cache or TLB operation maps to the same barrier: publish pending
        // guest writes to the host caches, then retire prior GPU work so
        // every later command observes the barrier. Unknown operations stay
        // refused and report the exact argument for the next diagnosis.
        if (method == BufferMethods::MemOpC) {
            break;
        }
        const u32 operation = method_call.argument >> 27;
        const bool known_operation =
            operation == 0x05 || operation == 0x09 || operation == 0x0a ||
            operation == 0x0b || operation == 0x0d || operation == 0x0e ||
            operation == 0x0f || operation == 0x10 || operation == 0x15 ||
            operation == 0x16;
        if (!known_operation) {
            std::array<char, 144> detail{};
            std::snprintf(detail.data(), detail.size(),
                          "Native GPFIFO puller method unsupported: method=0x%x sub=%u arg=0x%08x",
                          static_cast<unsigned>(method_call.method),
                          static_cast<unsigned>(method_call.subchannel),
                          method_call.argument);
            dma_pusher.FailNativeSubmission(detail.data());
        }
        dma_pusher.rasterizer->InvalidateGPUCache();
        dma_pusher.rasterizer->ReleaseFences();
        break;
    }
    case BufferMethods::SemaphoreAcquire: {
        // Native 0x1a carries the high semaphore payload, not a Maxwell wait.
        if (!Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                 .IsNative(&dma_pusher.channel_state))
            ProcessSemaphoreAcquire(dma_pusher);
        break;
    }
    case BufferMethods::SemaphoreRelease: {
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                .IsNative(&dma_pusher.channel_state))
            ProcessNativeSemaphoreExecute(dma_pusher, method_call.argument);
        else
            ProcessSemaphoreRelease(dma_pusher);
        break;
    }
    case BufferMethods::Yield: {
        // TODO(Kmather73): Research and implement this method.
        LOG_ERROR(HW_GPU, "Special puller engine method Yield not implemented");
        reject_unsupported_native();
        break;
    }
    default:
        LOG_ERROR(HW_GPU, "Special puller engine method {:X} not implemented", method);
        reject_unsupported_native();
        break;
    }
}

// Research-only native Ampere 3D MME. The per-DmaPusher interpreter is
// separate from Switch1 Maxwell macro code; unsupported paths fail closed.
void Puller::CallNative3D(DmaPusher& pusher, u32 method,
                          std::span<const u32> values, bool last) {
    if (!Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
            &pusher.channel_state)) {
        // Never reinterpret an ordinary Switch 1 Maxwell command as Ampere.
        UNIMPLEMENTED_MSG("Native 3D operation on a non-native GPU channel");
        return;
    }
    if (!native_3d || native_3d_failed) {
        // A retired Ampere macro channel cannot acknowledge a later GPFIFO
        // packet as executed. The maintained GPU worker catches this fault
        // and stops before publishing its guest queue completion fence.
        pusher.FailNativeSubmission("Native Ampere 3D macro channel unavailable");
    }
    auto& engine=pusher.channel_state.payload->maxwell_3d;
    const auto fail=[&](const char* why) {
        LOG_ERROR(HW_GPU, "Ampere native macro rejected: {}", why);
        native_3d_failed=true;
        native_macro_method=0;
        native_parameters.clear();
        // Logging a rejection and returning would let DMA advance through
        // commands that never executed, then signal a counterfeit fence.
        pusher.FailNativeSubmission(why);
    };
    // All authenticated C797 register writes, including the MME commit
    // stream, share the same final draw trigger. These six registers are
    // padding in the legacy Maxwell register layout; only the B/count
    // method executes a draw. Ordinary NS1 never reaches this owner.
    const auto write_native_register = [&](u32 addr, u32 value, bool final) {
        engine.CallMethod(pusher.system, addr, value, final);
        using Combined = Tegra::NativeCombinedDraw;
        if (!Combined::IsTrigger(addr)) return;
        const auto& regs = engine.regs;
        const auto& words = regs.reg_array;
        const auto draw = Combined::Decode(
            addr, words[Combined::ControlA], words[Combined::ControlB],
            words[addr - 1], words[addr],
            regs.global_base_vertex_index, regs.global_base_instance_index);
        if (!draw.valid) {
            fail("unsupported native combined draw control");
            return;
        }
        auto& manager = engine.draw_manager;
        manager.DrawDeferred(engine);
        auto& state = manager.draw_state;
        state.draw_mode = Tegra::Engines::Maxwell3D::DrawManager::DrawMode::General;
        state.instance_count = 0;
        state.draw_indexed = false;
        if (!draw.count || !draw.instances) return;
        const auto topology =
            static_cast<Tegra::Engines::Maxwell3D::Regs::PrimitiveTopology>(draw.topology);
        if (draw.indexed) {
            manager.DrawIndex(engine, topology, draw.first, draw.count,
                              draw.base_vertex, draw.base_instance, draw.instances);
        } else {
            manager.DrawArray(engine, topology, draw.first, draw.count,
                              draw.base_instance, draw.instances);
        }
    };
    // One C797 code/position RAM owner for BOTH GPFIFO uploads and method
    // writes emitted by a guest MME macro. Upstream Maxwell3D::ProcessMethodCall
    // dispatches those writes through its native macro owner, not the NS1
    // Maxwell uploader. Keep shadow replay and visible cursor increments.
    const auto upload_native = [&](u32 address, u32 raw) {
        using Shadow = Tegra::Engines::Maxwell3D::Regs::ShadowRamControl;
        const auto mode = engine.shadow_state.shadow_ram_control;
        u32 value = raw;
        if (mode == Shadow::Track || mode == Shadow::TrackWithFilter)
            engine.shadow_state.reg_array[address] = raw;
        else if (mode == Shadow::Replay)
            value = engine.shadow_state.reg_array[address];
        engine.regs.reg_array[address] = value;

        if (address == MAXWELL3D_REG_INDEX(load_mme.instruction_ptr)) {
            if (!native_3d->SetCodePointer(value))
                fail("instruction pointer outside 96-bit code RAM");
        } else if (address == MAXWELL3D_REG_INDEX(load_mme.instruction)) {
            if (!native_3d->PushCodeAndAdvanceGuestCursor(
                    value, engine.regs.reg_array[MAXWELL3D_REG_INDEX(load_mme.instruction_ptr)]))
                fail("native MME upload outside code RAM");
            // Match Lichii/Eglantine Maxwell3D::ProcessMacroUpload:
            // guest-visible instruction_ptr++ is distinct from the process-
            // shared 96-bit code RAM cursor. This also applies to code words
            // emitted by a guest MME macro after its transaction validates.
        } else if (address == MAXWELL3D_REG_INDEX(load_mme.start_address_ptr)) {
            if (!native_3d->SetPositionPointer(value))
                fail("invalid native macro bind pointer");
        } else if (address == MAXWELL3D_REG_INDEX(load_mme.start_address)) {
            if (!native_3d->BindPosition(value))
                fail("invalid 96-bit macro entry");
            ++engine.regs.reg_array[MAXWELL3D_REG_INDEX(load_mme.start_address_ptr)];
        }
    };
    if (!native_macro_method &&
        method >= MAXWELL3D_REG_INDEX(load_mme.instruction_ptr) &&
        method <= MAXWELL3D_REG_INDEX(load_mme.start_address)) {
        // GPFIFO non-incrementing packets may repeat a pointer register.
        // Lichii Maxwell3D::CallMultiMethod forwards every argument through
        // CallMethod, so each guest-selected upload cursor takes effect in
        // sequence; the final register readback is the last written value.
        for (u32 raw : values)
            upload_native(method, raw);
        return;
    }
    if (method>=0xe00) {
        if (method>=0x1000 || values.empty()) {
            fail("unsupported native MME method");
            return;
        }
        if (!native_macro_method) {
            if ((method&1u)!=0u) {
                fail("macro trigger must start at even method");
                return;
            }
            native_macro_method=method;
        }
        // Maxwell3D::ProcessMacro upstream keeps the first trigger as the
        // active program while ALL later 0xe00..0xfff writes are its FIFO,
        // including packets addressed to another macro pair. The last-call
        // boundary, not the continuation method number, ends that invocation.
        if (values.size() > Tegra::NativeAmpereMacroState::MaxFifo -
                             native_parameters.size()) {
            fail("native macro FIFO capacity exceeded");
            return;
        }
        native_parameters.insert(native_parameters.end(),values.begin(),values.end());
        if (!last) return;
        engine.ConsumeSink(pusher.system);
        bool bad_read{};
        const auto read=[&](u32 addr)->u32 {
            // Native C797 exposes 0xe00..0xfff as macro invocation
            // methods, not ordinary readable registers. As in Lichii
            // and Eglantine, MME_READ of that window yields zero rather
            // than aborting the current guest macro. Keep the explicit
            // out-of-range fault beyond the 0x1000 native method space.
            if (addr >= 0x1000) {
                bad_read=true;
                return 0;
            }
            if (addr >= Tegra::Engines::Maxwell3D::Regs::NUM_REGS)
                return 0;
            return engine.regs.reg_array[addr];
        };
        u32 rejected_emitted_method = ~u32{0};
        const auto allowed = [&](u32 addr, u32) {
            // TU104 MME outputs target the bound 3D engine, NOT GPFIFO
            // puller methods. The engine's 0x00..0x3f registers are part
            // of that address space (Lichii native MacroEngine::Execute).
            // Preserve the hard stop before recursive 0xe00+ macro calls.
            const bool valid = addr < Tegra::Engines::Maxwell3D::Regs::NUM_REGS;
            if (!valid) rejected_emitted_method = addr;
            return valid;
        };
        const auto commit = [&](u32 addr, u32 value) {
            if (addr >= MAXWELL3D_REG_INDEX(load_mme.instruction_ptr) &&
                addr <= MAXWELL3D_REG_INDEX(load_mme.start_address)) {
                // Commit validated MME-generated uploads to the same TU104
                // code/position RAM as direct GPFIFO uploads. The legacy
                // Maxwell3D::CallMethod would update only NS1 macro state.
                upload_native(addr, value);
            } else {
                write_native_register(addr, value, true);
            }
        };
        // The TU104 interpreter reports any failed emit callback as
        // "unsupported emitted method", whether the rejected operation
        // was a method address or a guest DMA transfer. Preserve its
        // already-fatal one-line receipt but identify the first DMA fault
        // without exposing guest addresses or dumping macro code.
        const char* native_dma_rejection = nullptr;
        Tegra::NativeMmeCbufWriteOverlay staged_cbuf_writes;
        // TU104/Ampere MME_DMA_WRITE and MME_DMA_REDUCTION write guest memory.
        // Stage those spans until the whole macro validates, like register
        // methods, so a late rejection never publishes partial guest writes.
        struct StagedGuestWrite {
            GPUVAddr address{};
            std::vector<u32> words;
        };
        std::vector<StagedGuestWrite> staged_guest_writes;
        // Overlay guest bytes written earlier in this macro onto a read/modify
        // buffer. Lichii commits MME_DMA_WRITE immediately, so a later DMA_READ
        // or DMA_REDUCTION in the same macro observes those words; staging must
        // preserve that ordering without publishing memory before validation.
        const auto overlay_staged_guest_writes =
            [&](GPUVAddr base, std::size_t byte_count, u8* destination) {
                for (const auto& staged : staged_guest_writes) {
                    for (std::size_t i = 0; i < staged.words.size(); ++i) {
                        const GPUVAddr word_address =
                            staged.address + GPUVAddr{i} * sizeof(u32);
                        for (std::size_t b = 0; b < sizeof(u32); ++b) {
                            const GPUVAddr at = word_address + GPUVAddr{b};
                            if (at < base)
                                continue;
                            const GPUVAddr offset = at - base;
                            if (offset >= byte_count)
                                continue;
                            destination[static_cast<std::size_t>(offset)] =
                                static_cast<u8>(staged.words[i] >> (b * 8));
                        }
                    }
                }
            };
        const auto mme_dma_effect =
            [&](u32 address, u32 count, std::vector<u32>& fifo,
                Tegra::NativeAmpereMacroState::DataRam& dram,
                const auto& staged_read, const auto& before_dram_write,
                const auto& staged_register_write) -> bool {
                // In Lichii, MME EMIT calls Maxwell3D::CallMethod right
                // away. Staging must preserve subsequent MME_READ values
                // for methods which advance a *different* GPU register.
                using NativeMME = Tegra::NativeAmpereMacroState;
                static constexpr NativeMME::Native3DReadbackMethods readback{
                    MAXWELL3D_REG_INDEX(load_mme.start_address),
                    MAXWELL3D_REG_INDEX(load_mme.start_address_ptr),
                    MAXWELL3D_REG_INDEX(load_mme.instruction),
                    MAXWELL3D_REG_INDEX(load_mme.instruction_ptr),
                    MAXWELL3D_REG_INDEX(falcon[4]),
                    // shadow_scratch is std::array: offsetof on [0] calls overloaded
                    // operator[] and is invalid in GCC's offsetof builtin.
                    // Its first word is the member's base offset (0x3400).
                    MAXWELL3D_REG_INDEX(shadow_scratch),
                    MAXWELL3D_REG_INDEX(const_buffer.buffer),
                    MAXWELL3D_REG_INDEX(const_buffer.offset),
                };
                // Maxwell3D::ProcessCBData writes the guest CBUF before a
                // subsequent TU104 DMA_READ. GPU methods remain atomic until
                // the entire macro validates; stage only an address/byte
                // overlay, BEFORE projecting the CBUF cursor's +4 side effect.
                staged_cbuf_writes.StageIfCbufData(
                    address, count, readback.cb_data_start,
                    MAXWELL3D_REG_INDEX(const_buffer.size),
                    MAXWELL3D_REG_INDEX(const_buffer.address_high),
                    MAXWELL3D_REG_INDEX(const_buffer.address_low),
                    readback.cb_data_offset, staged_read);
                NativeMME::ProjectNative3DRegisterEffects(
                    readback, address, staged_read, staged_register_write);
                constexpr u32 MemAddressA = 0x154;
                constexpr u32 MemAddressB = 0x155;
                constexpr u32 DataRamAddress = 0x156;
                constexpr u32 DmaRead = 0x157;
                constexpr u32 DmaReadFifoed = 0x158;
                constexpr u32 DmaWrite = 0x159;
                constexpr u32 DmaReduction = 0x15a;
                constexpr u32 DmaSync = 0x15c;
                if (address != DmaRead && address != DmaReadFifoed &&
                    address != DmaWrite && address != DmaReduction &&
                    address != DmaSync)
                    return true;
                if (address == DmaSync) {
                    // MME_DMA_SYNC writes the method argument into data RAM.
                    const std::size_t ram = staged_read(DataRamAddress);
                    if (ram < dram.size()) {
                        before_dram_write();
                        dram[ram] = count;
                    }
                    return true;
                }
                const GPUVAddr dest =
                    (GPUVAddr{staged_read(MemAddressA) & 0x1ffffffU} << 32) |
                    staged_read(MemAddressB);
                if (address == DmaWrite) {
                    constexpr u32 MaxDmaWords = 0x1000;
                    const std::size_t words =
                        (std::min)(std::size_t{count}, std::size_t{MaxDmaWords});
                    const std::size_t bytes = words * sizeof(u32);
                    if (bytes == 0)
                        return true;
                    if (!pusher.memory_manager.IsFullyMappedRange(dest, bytes)) {
                        native_dma_rejection = "MME DMA write guest range unmapped";
                        return false;
                    }
                    const std::size_t ram = staged_read(DataRamAddress);
                    StagedGuestWrite write{dest, std::vector<u32>(words, 0)};
                    for (std::size_t i = 0; i < words; ++i) {
                        write.words[i] = ram + i < dram.size() ? dram[ram + i] : 0U;
                    }
                    staged_guest_writes.emplace_back(std::move(write));
                    return true;
                }
                if (address == DmaReduction) {
                    const bool is_64 = ((count >> 8) & 1U) != 0;
                    const std::size_t bytes = is_64 ? sizeof(u64) : sizeof(u32);
                    if (!pusher.memory_manager.IsFullyMappedRange(dest, bytes)) {
                        native_dma_rejection = "MME DMA reduction guest range unmapped";
                        return false;
                    }
                    // Retire queued query/conditional writes and any GPU-dirty
                    // buffer covering the scalar before read-modify-write.
                    const GPUVAddr probe_start =
                        dest - (std::min)(dest, GPUVAddr{15});
                    const std::size_t probe_bytes =
                        bytes + static_cast<std::size_t>(dest - probe_start);
                    if (pusher.memory_manager.IsMemoryDirty(
                            probe_start, probe_bytes, VideoCommon::CacheType::QueryCache)) {
                        pusher.memory_manager.FlushRegion(
                            probe_start, probe_bytes, VideoCommon::CacheType::QueryCache);
                        pusher.system.GPU().Renderer().ReadRasterizer()->ReleaseFences(true);
                    }
                    if (pusher.memory_manager.IsMemoryDirty(
                            dest, bytes, VideoCommon::CacheType::BufferCache)) {
                        pusher.memory_manager.FlushRegion(
                            dest, bytes, VideoCommon::CacheType::BufferCache);
                    }
                    std::array<u32, 2> current{};
                    pusher.memory_manager.ReadBlock(dest, current.data(), bytes);
                    // Preserve same-macro read-after-write against CBUF and DMA
                    // writes staged earlier in this invocation.
                    staged_cbuf_writes.Apply(
                        dest, std::span<u32>{current.data(), bytes / sizeof(u32)});
                    overlay_staged_guest_writes(
                        dest, bytes, reinterpret_cast<u8*>(current.data()));
                    const u32 ram = staged_read(DataRamAddress);
                    StagedGuestWrite write{dest, {}};
                    if (is_64) {
                        const u64 lo = ram < dram.size() ? dram[ram] : 0U;
                        const u64 hi = ram + 1 < dram.size() ? dram[ram + 1] : 0U;
                        const u64 operand = lo | (hi << 32);
                        const u64 cur = u64{current[0]} | (u64{current[1]} << 32);
                        const u64 updated =
                            Tegra::TuringMacroInterpreter::ApplyDmaReduction<u64, s64>(
                                count, cur, operand);
                        write.words = {static_cast<u32>(updated), static_cast<u32>(updated >> 32)};
                    } else {
                        const u32 operand = ram < dram.size() ? dram[ram] : 0U;
                        const u32 updated =
                            Tegra::TuringMacroInterpreter::ApplyDmaReduction<u32, s32>(
                                count, current[0], operand);
                        write.words = {updated};
                    }
                    staged_guest_writes.emplace_back(std::move(write));
                    return true;
                }

                // TU104 MME_MEM_ADDRESS_A encodes the high GPU VA bits
                // through bit 24 (Lichii/Mesa). Do not truncate to the
                // 49-bit GMMU width HERE: a noncanonical guest address must
                // fail the fully-mapped-range check below, never alias into
                // a valid low GPU page and read unrelated guest memory.
                // ReadBlock flushes GPU-dirty buffers before CPU access.
                // Lichii/Eglantine cap TU104 MME_DMA_READ transfer size
                // at 0x1000 words even when the guest writes a larger count.
                // The native macro's initial parameters and DMA-loaded
                // words share a vector but not the *input argument* limit.
                // Lichii/Eglantine cap EACH DMA at 0x1000 words; a caller
                // with even one original parameter must still be able to
                // append all 0x1000 words. Bound only aggregate memory.

                const GPUVAddr source =
                    (GPUVAddr{staged_read(MemAddressA) & 0x1ffffffU} << 32) |
                    staged_read(MemAddressB);
                const std::size_t words =
                    (std::min)(std::size_t{count},
                               Tegra::NativeAmpereMacroState::MaxFifo);
                const std::size_t bytes = words * sizeof(u32);
                const std::size_t ram = staged_read(DataRamAddress);
                if (address == DmaReadFifoed &&
                    (fifo.size() > Tegra::NativeAmpereMacroState::MaxDynamicFifo ||
                     words > Tegra::NativeAmpereMacroState::MaxDynamicFifo - fifo.size())) {
                    native_dma_rejection = "MME DMA load FIFO exhausted";
                    return false;
                }
                // TU104 MME_DMA_READ writes only in-range DRAM words. Lichii
                // and Eglantine ignore the tail past 0xc00 instead of
                // terminating the macro; the FIFOED variant still has its
                // independent, strict bounded FIFO admission above.
                if (bytes == 0)
                    return true;
                if (!pusher.memory_manager.IsFullyMappedRange(source, bytes)) {
                    native_dma_rejection = "MME DMA guest range unmapped";
                    return false;
                }

                // Guest conditional-render/query counters can still be queued
                // for fence retirement even though their GPU VA is mapped.
                // Lichii's NS2 QueryDma::FlushPending synchronizes these reports
                // before MME_DMA_READ. In Encore, QueryCache::FlushRegion calls
                // ReleaseFences(false), which is a no-op on async Vulkan. Force
                // backend retirement only for a DIRTY query-backed DMA span,
                // never for ordinary buffers or NS1 shader/texture reads.
                // A timestamped TU104 query report spans up to 16 bytes.
                // Its timestamp can overlap this DMA read even when the
                // report begins before source (QueryDma::HoldsReports upstream).
                // Probe only this native-MME read; NS1/ordinary buffers stay
                // on their existing memory and fence paths.
                constexpr GPUVAddr QueryReportOverlap = 15;
                const GPUVAddr query_probe_start =
                    source - (std::min)(source, QueryReportOverlap);
                const std::size_t query_probe_bytes =
                    bytes + static_cast<std::size_t>(source - query_probe_start);
                const bool query_pending = pusher.memory_manager.IsMemoryDirty(
                    query_probe_start, query_probe_bytes, VideoCommon::CacheType::QueryCache);
                if (query_pending) {
                    pusher.memory_manager.FlushRegion(
                        query_probe_start, query_probe_bytes, VideoCommon::CacheType::QueryCache);
                    pusher.system.GPU().Renderer().ReadRasterizer()->ReleaseFences(true);
                }
                std::array<u32, Tegra::NativeAmpereMacroState::MaxFifo> data{};
                pusher.memory_manager.ReadBlock(source, data.data(), bytes);
                // A concurrent unmap/remap must not turn a validated native MME
                // read into a silent zero/foreign-page fetch.
                if (!pusher.memory_manager.IsFullyMappedRange(source, bytes)) {
                    native_dma_rejection = "MME DMA guest mapping changed";
                    return false;
                }
                // Preserve same-macro read-after-write: the guest DMA sees
                // CBUF words emitted earlier in this invocation, without
                // exposing any of them to actual GPU memory before commit.
                staged_cbuf_writes.Apply(source, std::span<u32>{data.data(), words});
                // Lichii commits MME_DMA_WRITE immediately; preserve a later
                // DMA_READ seeing the guest words staged earlier in this macro.
                overlay_staged_guest_writes(source, bytes,
                                            reinterpret_cast<u8*>(data.data()));
                if (address == DmaReadFifoed) {
                    fifo.insert(fifo.end(), data.begin(), data.begin() + words);
                } else if (ram < dram.size()) {
                    // DMA_READ changes DRAM; FIFOED modifies only the load FIFO.
                    // Snapshot after the guest span is authenticated but before
                    // the first RAM write, preserving rollback on late failure.
                    before_dram_write();
                    // Clip at the DRAM boundary without ever forming an
                    // out-of-range iterator or wrapping a guest u32 cursor.
                    // ReadBlock above still authenticates the full GPU span
                    // and flushes its cache-backed contents before copying.
                    std::copy_n(data.begin(), (std::min)(words, dram.size() - ram),
                                dram.begin() + ram);
                }
                return true;
            };
        // MME register reads must observe the value that Maxwell3D will
        // actually publish. Shadow RAM Replay replaces an emitted argument
        // with the previously tracked register, including the DMA address,
        // word count, and any register read later in the same macro.
        // Reconstruct tracked shadow writes lazily only if Replay is used:
        // the normal Track/Passthrough hot path allocates no second map.
        using ShadowMode = Tegra::Engines::Maxwell3D::Regs::ShadowRamControl;
        constexpr u32 ShadowControlMethod = MAXWELL3D_REG_INDEX(shadow_ram_control);
        const ShadowMode initial_shadow_mode = engine.shadow_state.shadow_ram_control;
        ShadowMode staged_shadow_mode = initial_shadow_mode;
        std::unordered_map<u32, u32> staged_shadow_ram;
        bool shadow_replay_materialized = false;
        const auto project_shadow_value =
            [&](u32 address, u32 value,
                std::span<const std::pair<u32, u32>> preceding) -> u32 {
                if (staged_shadow_mode == ShadowMode::Replay &&
                    !shadow_replay_materialized) {
                    ShadowMode earlier_mode = initial_shadow_mode;
                    for (const auto& [reg, raw] : preceding) {
                        if (earlier_mode == ShadowMode::Track ||
                            earlier_mode == ShadowMode::TrackWithFilter)
                            staged_shadow_ram[reg] = raw;
                        if (reg == ShadowControlMethod)
                            earlier_mode = static_cast<ShadowMode>(raw);
                    }
                    shadow_replay_materialized = true;
                }
                u32 applied = value;
                if (staged_shadow_mode == ShadowMode::Replay) {
                    const auto found = staged_shadow_ram.find(address);
                    applied = found == staged_shadow_ram.end()
                                  ? engine.shadow_state.reg_array[address]
                                  : found->second;
                } else if (shadow_replay_materialized &&
                           (staged_shadow_mode == ShadowMode::Track ||
                            staged_shadow_mode == ShadowMode::TrackWithFilter)) {
                    staged_shadow_ram[address] = value;
                }
                // ProcessMethodCall uses the non-shadow argument here, even
                // if the old mode replayed this control register's value.
                if (address == ShadowControlMethod)
                    staged_shadow_mode = static_cast<ShadowMode>(value);
                return applied;
            };
        Tegra::NativeAmpereMacroState::Result outcome{};
        try {
            outcome = native_3d->ExecuteStagedWithEffects(
                native_macro_method, std::span<const u32>{native_parameters},
                read, allowed, mme_dma_effect, commit,
                [&] { return !bad_read; }, project_shadow_value);
        } catch (...) {
            // A method commit may already have reached the GPU. Retire
            // this native channel, never resume its partially applied MME.
            fail("native 3D MME staging/commit exception");
            return;
        }
        if (!outcome.success || bad_read) {
            // The PS5 crash path must retain the FIRST interpreter rejection.
            // A generic error loses whether the failure was a FIFO underflow,
            // MME register read, invalid opcode, or unsupported method. This
            // message is bounded, emitted only on the already-fatal path and
            // contains no guest instructions, addresses or parameter values.
            const std::string_view cause =
                bad_read ? std::string_view{"invalid guest MME register read"}
                         : native_dma_rejection
                               ? std::string_view{native_dma_rejection}
                         : outcome.error.empty()
                               ? std::string_view{"unspecified MME rejection"}
                               : outcome.error;
            std::array<char, 256> detail{};
            const int written = std::snprintf(
                detail.data(), detail.size(),
                "native MME interpreter or register access failure: "
                "cause=%.*s macro=0x%x pc=0x%x consumed=%zu/%zu",
                static_cast<int>((std::min)(cause.size(), std::size_t{96})),
                cause.data(), native_macro_method, outcome.pc,
                outcome.consumed, native_parameters.size());
            // One fatal-only discriminator for a native SDK macro which
            // consumed all arguments but kept running at the instruction
            // ceiling. No proprietary code or guest-memory words are logged.
            if (cause == "instruction limit exceeded" && written >= 0 &&
                static_cast<std::size_t>(written) < detail.size()) {
                std::snprintf(detail.data() + written, detail.size() - written,
                              " loop_rem=%u loop=%x-%x pc_op=%u,%u pc_imm=%x,%x",
                              outcome.loop_remaining, outcome.loop_first,
                              outcome.loop_last, outcome.pc_ops[0],
                              outcome.pc_ops[1], outcome.pc_immediates[0],
                              outcome.pc_immediates[1]);
            }
            // Only on a rejected GPU-method output: report its register
            // index once in the existing fatal message. The invoked macro
            // number (e.g. 0xe18) is NOT necessarily the emitted method.
            // No instruction words or guest memory contents are logged.
            if (cause == "data RAM read out of bounds" ||
                cause == "data RAM write out of bounds") {
                if (written >= 0 && static_cast<std::size_t>(written) < detail.size()) {
                    std::snprintf(detail.data() + written, detail.size() - written,
                                  " op=%u lane=%u x=%x y=%x sa=%u sb=%u imm=%x",
                                  outcome.failure_op, outcome.failure_lane,
                                  outcome.failure_x, outcome.failure_y,
                                  outcome.failure_src_a, outcome.failure_src_b,
                                  outcome.failure_imm);
                }
            }
            if (rejected_emitted_method != ~u32{0} && written >= 0 &&
                static_cast<std::size_t>(written) < detail.size()) {
                std::snprintf(detail.data() + written, detail.size() - written,
                              " emitted=0x%x", rejected_emitted_method);
            }
            fail(detail.data());
            return;
        }
        if (!staged_guest_writes.empty()) {
            try {
                for (const auto& staged : staged_guest_writes) {
                    const std::size_t bytes = staged.words.size() * sizeof(u32);
                    if (bytes && !pusher.memory_manager.IsFullyMappedRange(
                                     staged.address, bytes)) {
                        fail("MME DMA write guest mapping changed");
                        return;
                    }
                }
                for (const auto& staged : staged_guest_writes) {
                    const std::size_t bytes = staged.words.size() * sizeof(u32);
                    if (bytes)
                        pusher.memory_manager.WriteBlock(
                            staged.address, staged.words.data(), bytes);
                }
            } catch (...) {
                fail("MME DMA guest write commit exception");
                return;
            }
        }
        native_macro_method=0;
        native_parameters.clear();
        engine.draw_manager.DrawDeferred(engine);
        return;
    }
    if (native_macro_method) {
        fail("native macro interrupted by ordinary GPU register write");
        return;
    }
    if (method>=Tegra::Engines::Maxwell3D::Regs::NUM_REGS) {
        fail("native 3D register outside compatible Maxwell range");
        return;
    }
    for (size_t i=0;i<values.size();++i)
        write_native_register(method,values[i],last && i+1==values.size());
}

// TU104 Compute MME upload / execution; separate from 3D and all NS1
// Maxwell macro code. Executed macro PCAS writes reach the real QMD3 owner.
void Puller::CallNativeCompute(DmaPusher& pusher, u32 method,
                               std::span<const u32> values, bool last,
                               u32 subchannel) {
    if (!Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
            &pusher.channel_state)) return; // Preserve NS1 Maxwell routing.
    if (native_compute_failed)
        pusher.FailNativeSubmission("Native Ampere Compute macro channel unavailable");
    // NX2 uses the graphics MME code/position RAM for Compute until the
    // guest explicitly selects a Compute upload via 0x45/0x47. Do not
    // manufacture an empty Compute macro bank for a 3D-shared invocation.
    // The chosen bank remains channel-local and both share the same DRAM.
    // Uploads issued by the Compute MME itself can first select the
    // Compute-only TU104 bank, just like direct GPFIFO writes. Lichii's
    // ProcessNativeMethod switches the active macro owner on 0x45/0x47.
    const auto select_compute_upload_bank = [&]() -> Tegra::NativeAmpereMacroState* {
        if (!native_compute) {
            const auto banks = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                                   .AcquireNativeMacroBanks(&pusher.channel_state);
            if (!banks)
                pusher.FailNativeSubmission("Native Compute process code bank unavailable");
            native_compute = std::make_unique<Tegra::NativeAmpereMacroState>(
                &native_mme_dram, banks->compute);
        }
        return native_compute.get();
    };
    if (method == 0x45 || method == 0x47)
        select_compute_upload_bank();
    if (!native_compute && !native_3d) {
        const auto banks = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                               .AcquireNativeMacroBanks(&pusher.channel_state);
        if (!banks)
            pusher.FailNativeSubmission("Native graphics process code bank unavailable");
        native_3d = std::make_unique<Tegra::NativeAmpereMacroState>(
            &native_mme_dram, banks->graphics);
    }
    auto* const compute_macro = native_compute ? native_compute.get() : native_3d.get();
    const auto fail = [&](const char* reason) {
        native_compute_failed = true;
        native_compute_macro_method = 0;
        native_compute_parameters.clear();
        LOG_ERROR(HW_GPU, "Native Ampere Compute MME rejected: {}", reason);
        // Once a real Compute QMD/PCAS method may have been partially
        // applied, retire the GPU worker rather than acknowledging success
        // and silently ignoring all future methods on this guest channel.
        pusher.FailNativeSubmission(reason);
    };
    // Publish native Compute uploads through the SAME owner whether
    // they arrive from the GPFIFO or from a staged MME-generated method.
    // The Kepler NS1 CallMethod must never receive TU104 code words.
    const auto upload_native = [&](u32 reg, u32 value) {
        auto* const bank = (reg == 0x45 || reg == 0x47)
                               ? select_compute_upload_bank()
                               : (native_compute ? native_compute.get() : native_3d.get());
        if (reg == 0x45) {
            if (!bank->SetCodePointer(value))
                fail("compute MME code pointer invalid");
        } else if (reg == 0x46) {
            if (!bank->PushCode(value))
                fail("compute MME upload exceeded code RAM");
        } else if (reg == 0x47) {
            if (!bank->SetPositionPointer(value))
                fail("compute MME position pointer invalid");
        } else if (reg == 0x48) {
            if (!bank->BindPosition(value, false))
                fail("compute MME entry not uploaded");
        }
        pusher.channel_state.payload->kepler_compute.regs.reg_array[reg] = value;
    };
    if (!native_compute_macro_method && method >= 0x45 && method <= 0x48) {
        // As in Lichii KeplerCompute::CallMultiMethod, a non-incrementing
        // GPFIFO packet can write the same MME upload pointer repeatedly.
        // Replay each guest word rather than retiring a valid GPU channel.
        for (u32 value : values)
            upload_native(method, value);
        return;
    }
    if (method >= 0xe00) {
        if (method >= 0x1000 || values.empty()) {
            fail("invalid compute MME method");
            return;
        }
        if (!native_compute_macro_method) {
            if (method & 1u) {
                fail("compute MME must start at even method");
                return;
            }
            native_compute_macro_method = method;
        }
        // As for C797, C7C0 macro FIFO continuations may target any
        // 0xe00..0xfff method. Preserve the initial program/position until
        // the final packet; do not reinterpret a continuation as a new call.
        if (values.size() > Tegra::NativeAmpereMacroState::MaxFifo -
                                 native_compute_parameters.size()) {
            fail("compute MME FIFO limit");
            return;
        }
        native_compute_parameters.insert(native_compute_parameters.end(),
                                         values.begin(), values.end());
        if (!last) return;
        auto& engine = pusher.channel_state.payload->kepler_compute;
        // Ampere MME register operands are guest-controlled. Returning zero
        // for an out-of-range read used to make malformed scripts appear
        // successful, potentially issuing later QMD work with fake state.
        bool invalid_compute_register_read = false;
        static_assert(Tegra::Engines::KeplerCompute::Regs::NUM_REGS ==
                          NativeComputeLegacyEnd,
                      "Native Compute upper method window must not alter NS1 Kepler ABI");
        // C7C0's native register array in Lichii/Eglantine has 0x1000
        // entries. Macro invocation methods 0xe00..0xfff are handled
        // before any register publication and therefore read as zero;
        // they are NOT ordinary writable methods. Reject only an actual
        // out-of-range MME_READ (>= 0x1000), keeping emitted methods
        // constrained to the separate 0x000..0xdff window below.
        constexpr u32 NativeComputeReadRegisterEnd = 0x1000;
        const auto read = [&](u32 index) -> u32 {
            if (index >= NativeComputeReadRegisterEnd) {
                invalid_compute_register_read = true;
                return 0;
            }
            if (index >= NativeComputeRegisterEnd)
                return 0;
            if (index >= NativeComputeLegacyEnd)
                return native_compute_upper_registers[index - NativeComputeLegacyEnd];
            return engine.regs.reg_array[index];
        };
        const auto allowed = [&](u32 reg, u32) {
            return !invalid_compute_register_read && reg < NativeComputeRegisterEnd;
        };
        const auto commit = [&](u32 reg, u32 value) {
            if (reg == 0xae || reg == 0xaf || reg == 0xb0) {
                // The native PCAS/launch trigger is also a readable 3D/Compute
                // register. Lichii and Eglantine publish the argument before
                // executing the trigger; a later MME_READ must see that value.
                // Do not call legacy KeplerCompute::CallMethod here: the
                // specialized native QMD owner already dispatches it.
                engine.regs.reg_array[reg] = value;
                ProcessNativeComputeQmd(pusher, reg, value, subchannel);
            } else if (reg >= 0x45 && reg <= 0x48) {
                // Native MME uploads can be generated by another macro.
                // Direct and emitted writes must share the same TU104
                // code/position owner, not the legacy Kepler uploader.
                upload_native(reg, value);
            } else if (Tegra::NativeComputePlainRegister(reg)) {
                // Commit the validated register snapshot in emission order.
                if (reg >= NativeComputeLegacyEnd)
                    native_compute_upper_registers[reg - NativeComputeLegacyEnd] = value;
                else
                    engine.regs.reg_array[reg] = value;
            } else {
                engine.CallMethod(pusher.system, reg, value, true);
                if (reg == 0x6c3)
                    ProcessNativeComputeReportSemaphore(pusher, value);
                if (reg == 0x107)
                    ProcessNativeComputeInlineQmd(pusher, subchannel);
            }
        };
        Tegra::NativeAmpereMacroState::Result result{};
        try {
            result = compute_macro->ExecuteStaged(
                native_compute_macro_method, native_compute_parameters,
                read, allowed, commit,
                [&] { return !invalid_compute_register_read; });
        } catch (...) {
            // Part of a QMD/PCAS method sequence might have committed.
            // Never resume this native Compute channel after an exception.
            fail("native Compute MME staging/commit exception");
            return;
        }
        if (!result.success || invalid_compute_register_read) {
            // Retain the FIRST C7C0 interpreter failure before fail() clears
            // this invocation. This is emitted only on the fatal guest path:
            // no per-method logging and no guest memory/instruction dump.
            const std::string_view cause =
                invalid_compute_register_read
                    ? std::string_view{"invalid guest MME register read"}
                    : result.error.empty()
                          ? std::string_view{"unspecified MME rejection"}
                          : result.error;
            std::array<char, 256> detail{};
            const int written = std::snprintf(
                detail.data(), detail.size(),
                "compute MME interpreter or register access rejected: "
                "cause=%.*s macro=0x%x pc=0x%x consumed=%zu/%zu",
                static_cast<int>((std::min)(cause.size(), std::size_t{96})),
                cause.data(), native_compute_macro_method, result.pc,
                result.consumed, native_compute_parameters.size());
            if ((cause == "data RAM read out of bounds" ||
                 cause == "data RAM write out of bounds") &&
                written >= 0 && static_cast<std::size_t>(written) < detail.size()) {
                std::snprintf(detail.data() + written, detail.size() - written,
                              " op=%u lane=%u x=%x y=%x sa=%u sb=%u imm=%x",
                              result.failure_op, result.failure_lane,
                              result.failure_x, result.failure_y,
                              result.failure_src_a, result.failure_src_b,
                              result.failure_imm);
            }
            fail(detail.data());
            return;
        }
        native_compute_macro_method = 0;
        native_compute_parameters.clear();
        return;
    }
    if (native_compute_macro_method) {
        fail("compute MME FIFO interrupted");
        return;
    }
    if (method >= NativeComputeRegisterEnd) {
        fail("compute method outside declared register file");
        return;
    }
    auto& engine = pusher.channel_state.payload->kepler_compute;
    if (Tegra::NativeComputePlainRegister(method)) {
        // The native bulk method writes one register repeatedly. No trigger
        // observes intermediate values for plain registers, so one final
        // assignment is identical to calling KeplerCompute for every word.
        if (!values.empty()) {
            if (method >= NativeComputeLegacyEnd)
                native_compute_upper_registers[method - NativeComputeLegacyEnd] = values.back();
            else
                engine.regs.reg_array[method] = values.back();
        }
        return;
    }
    for (u32 value : values) {
        if (method == 0xae || method == 0xaf || method == 0xb0) {
            // Mirror the same register publication on direct GPFIFO writes.
            engine.regs.reg_array[method] = value;
            ProcessNativeComputeQmd(pusher, method, value, subchannel);
        } else {
            engine.CallMethod(pusher.system, method, value, true);
            if (method == 0x6c3)
                ProcessNativeComputeReportSemaphore(pusher, value);
            if (method == 0x107)
                ProcessNativeComputeInlineQmd(pusher, subchannel);
        }
    }
}

// Native Ampere inline QMD: the register window 0xC8..0x107 contains
// all 64 descriptor words. The final write (0x107) publishes a complete
// descriptor to guest GPU memory; NVN2 may then launch it immediately.
// Use the renderer's coherent inline upload, not a raw store that bypasses
// its shader, buffer, texture and query invalidation.
void Puller::ProcessNativeComputeInlineQmd(DmaPusher& pusher, u32 subchannel) {
    auto& registry = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
    const auto ticket = registry.CaptureTicket(&pusher.channel_state);
    const auto compute = registry.CaptureComputeTicket(
        &pusher.channel_state.payload->kepler_compute);
    if (!ticket || !compute || !registry.IsComputeCurrent(
            &pusher.channel_state.payload->kepler_compute, *compute) ||
        ticket->process != compute->process ||
        ticket->generation != compute->generation ||
        ticket->channel_generation != compute->channel_generation ||
        !pusher.rasterizer) {
        // An inline QMD cannot be acknowledged after its process/engine
        // epoch was revoked. The GPFIFO worker must retire this submission.
        pusher.FailNativeSubmission("Native inline QMD has no live GPU owner");
    }

    auto& regs = pusher.channel_state.payload->kepler_compute.regs.reg_array;
    const u64 qmd_units = (u64{regs[0xc6]} << 32) | regs[0xc7];
    // Native QMD addresses are 256-byte units in the NS2 49-bit GPU VA
    // domain. Unlike the legacy PCAS pointer, the inline register pair can
    // describe the upper nine address bits without truncation.
    if (qmd_units >= (u64{1} << 41)) {
        LOG_ERROR(HW_GPU, "Native inline QMD destination exceeds 49-bit GPU VA");
        pusher.FailNativeSubmission("Native inline QMD GPU address invalid");
    }
    const GPUVAddr address = qmd_units << 8;
    Tegra::NativeQmdScheduler::Descriptor descriptor{};
    std::copy_n(regs.begin() + 0xc8, descriptor.size(), descriptor.begin());
    if (!pusher.memory_manager.IsFullyMappedRange(address, sizeof(descriptor))) {
        LOG_ERROR(HW_GPU, "Native inline QMD destination is unmapped");
        pusher.FailNativeSubmission("Native inline QMD destination unmapped");
    }
    pusher.rasterizer->AccelerateInlineToMemory(
        address, sizeof(descriptor),
        std::span<const u8>{reinterpret_cast<const u8*>(descriptor.data()),
                            sizeof(descriptor)});
    // Some inline descriptors are staged without immediate execution.
    // Honor the same PCAS admission condition as the NX2 compute engine.
    const u32 control = regs[0xa7];
    if (!(control & (1U << 24)) && (descriptor[4] & (1U << 12)))
        return;
    // The full address is already validated and the 256-byte descriptor is
    // uploaded. Never downcast it into a 32-bit PCAS register: upper QMD3
    // addresses are legitimate and the legacy register must remain untouched.
    ProcessNativeComputeQmdAt(pusher, address, 3, subchannel, 0x107);
}

// Native Ampere SET_REPORT_SEMAPHORE_A-D (0x6c0-0x6c3).
// Keep this path separate from Maxwell compute; direct writes and the TU104
// MME emit both reach this owner after the register file is updated.
void Puller::ProcessNativeComputeReportSemaphore(DmaPusher& pusher, u32 control) {
    auto& registry = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
    const auto* channel = &pusher.channel_state;
    auto* memory = &pusher.memory_manager;
    const auto ticket = registry.CaptureTicket(channel);
    const auto compute = registry.CaptureComputeTicket(
        &pusher.channel_state.payload->kepler_compute);
    if (!ticket || !compute || !registry.IsComputeCurrent(
            &pusher.channel_state.payload->kepler_compute, *compute) ||
        ticket->process != compute->process ||
        ticket->generation != compute->generation ||
        ticket->channel_generation != compute->channel_generation ||
        !pusher.rasterizer) {
        pusher.FailNativeSubmission("Native Compute report semaphore owner revoked");
    }

    const auto& regs = pusher.channel_state.payload->kepler_compute.regs.reg_array;
    const GPUVAddr address =
        (GPUVAddr{regs[0x6c0] & 0x1ffffffU} << 32) | regs[0x6c1];
    const u32 payload = regs[0x6c2];
    const u32 operation = control & 3U;
    const bool one_word = (control & (1U << 28)) != 0;
    const bool reduction_enabled = (control & (1U << 3)) != 0;
    const std::size_t write_bytes =
        (reduction_enabled || one_word) ? sizeof(u32) : 16U;
    // Donkey Kong Bananza programs SET_REPORT_SEMAPHORE_A-D with a cleared
    // address and operation=0 (release) at startup: operation=0 address=0x0.
    // A cleared address cannot name guest memory, so the report has no
    // observable destination. Lichii/EglantinePS5 do not fail the channel on
    // this encoding; aborting the submission leaves the title stuck. Ignore
    // only this exact no-op encoding; any nonzero address or other operation
    // keeps the strict admission below.
    if (address == 0 && operation == 0) {
        LOG_WARNING(HW_GPU,
                    "Native Compute report semaphore ignored: null address no-op "
                    "control={:#x} regs={:#x},{:#x},{:#x}",
                    control, regs[0x6c0], regs[0x6c1], regs[0x6c2]);
        return;
    }
    if ((operation != 0 && operation != 2) ||
        !Tegra::NativeComputeSemaphoreSpanValid(address, write_bytes) ||
        !memory->IsFullyMappedRange(address, write_bytes)) {
        LOG_ERROR(HW_GPU, "Native Compute report semaphore rejected: operation={} address={:#x}",
                  operation, address);
        // Refusing a release but advancing GPFIFO would allow dependent
        // guests to observe a completed queue with no matching semaphore.
        pusher.FailNativeSubmission("Native Compute report semaphore invalid");

    }
    // QueryCacheBase::CounterReport silently skips reports without a CPU
    // backing alias. Reductions also require a coherent guest word at GPU
    // retirement. Both must fail before scheduling an irreversible fence:
    // otherwise dependent channels can wait on a semaphore never written.
    if (!memory->GpuToCpuAddress(address, write_bytes)) {
        pusher.FailNativeSubmission("Native Compute report semaphore missing CPU backing");
    }
    if (reduction_enabled || one_word) {
        const auto process_ticket = ProcessTicket(*ticket);
        const auto mirror =
            Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance()
                .SemaphoreMirrorAddress(process_ticket, address);
        const auto* const backing = memory->GetPointer(address);
        const auto* const mirror_backing =
            mirror ? memory->GetPointer(*mirror) : nullptr;
        if (!backing ||
            (mirror &&
             (!memory->IsFullyMappedRange(*mirror, sizeof(u32)) ||
              !mirror_backing))) {
            pusher.FailNativeSubmission(
                "Native Compute report semaphore backing unavailable");
        }
        const u32 reduction = (control >> 9) & 7U;
        auto& process_registry =
            Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
        const auto release_device =
            memory->GpuToCpuAddress(address, sizeof(u32));
        if (!release_device ||
            !process_registry.BeginGpuSemaphoreRelease(
                process_ticket, address, *release_device)) {
            pusher.FailNativeSubmission(
                "Native Compute report GPU producer provenance unavailable");
        }
        if (!QueueNativeSemaphoreRelease(pusher, process_ticket, address, *release_device,
            [channel, memory, ticket = *ticket, process_ticket, address,
             payload, reduction, reduction_enabled, backing, mirror,
             mirror_backing, release_device = *release_device] {
                auto& process_registry =
                    Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
                SCOPE_EXIT {
                    process_registry.EndGpuSemaphoreRelease(
                        process_ticket, address, release_device);
                };
                // The deferred fence may execute after a sparse GMMU unmap.
                // Never let a guest-memory exception unwind through Vulkan
                // retirement or fabricate a completed reduction/release.
                try {
                    auto& current =
                        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
                    if (!current.IsCurrent(channel, ticket)) return;
                    if (!Tegra::NativeComputeSemaphoreSpanValid(address, sizeof(u32)) ||
                        !memory->IsFullyMappedRange(address, sizeof(u32)) ||
                        memory->GetPointer(address) != backing ||
                        (mirror &&
                         (!memory->IsFullyMappedRange(*mirror, sizeof(u32)) ||
                          memory->GetPointer(*mirror) != mirror_backing))) {
                        throw std::runtime_error(
                            "Native Compute report semaphore backing revoked after GPU submission");
                    }
                    if (!PublishNativeSemaphoreWord(
                            *memory, process_ticket, address, mirror,
                            reduction_enabled,
                            [payload, reduction, reduction_enabled](u32 old_value) {
                                return reduction_enabled
                                    ? Tegra::NativeComputeSemaphoreReduction(
                                          old_value, payload, reduction)
                                    : payload;
                            })) {
                        throw std::runtime_error(
                            "Native Compute semaphore mirror publication failed");
                    }
                } catch (...) {
#ifdef PS5_NATIVE
                    auto failure = std::current_exception();
                    Eden::RecordGpuFailure(failure);
                    Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                        .ReportFault(channel);
#endif
                }
            })) {
            pusher.FailNativeSubmission(
                "Native Compute report requires strict Vulkan retirement");
        }
    } else {
        // C7C0's long report writes a 64-bit payload and a 64-bit GPU
        // timestamp. The generic QueryCache/HasTimeout path can publish both
        // immediately at reduced GPU accuracy, before this native dispatch
        // completes. This is still a guest GPU release: retire a REAL Vulkan
        // fence first, preserving the exact 16-byte layout and write order.
        const auto* const value_backing = memory->GetPointer(address);
        const auto* const timestamp_backing =
            memory->GetPointer(address + sizeof(u64));
        if (!value_backing || !timestamp_backing) {
            pusher.FailNativeSubmission(
                "Native Compute timestamp report backing unavailable");
        }
        const auto process_ticket = ProcessTicket(*ticket);
        auto& process_registry =
            Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
        const auto release_device =
            memory->GpuToCpuAddress(address, sizeof(u32));
        if (!release_device ||
            !process_registry.BeginGpuSemaphoreRelease(
                process_ticket, address, *release_device)) {
            pusher.FailNativeSubmission(
                "Native Compute timestamp GPU producer provenance unavailable");
        }
        if (!QueueNativeSemaphoreRelease(
                pusher, process_ticket, address, *release_device,
                [channel, memory, ticket = *ticket, process_ticket, address, payload,
                 value_backing, timestamp_backing, core = &pusher.system,
                 release_device = *release_device] {
                    auto& process_registry =
                        Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
                    SCOPE_EXIT {
                        process_registry.EndGpuSemaphoreRelease(
                            process_ticket, address, release_device);
                    };
                    try {
                        auto& current =
                            Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
                        if (!current.IsCurrent(channel, ticket)) return;
                        if (!Tegra::NativeComputeSemaphoreSpanValid(address, 16U) ||
                            !memory->IsFullyMappedRange(address, 16U) ||
                            memory->GetPointer(address) != value_backing ||
                            memory->GetPointer(address + sizeof(u64)) !=
                                timestamp_backing) {
                            throw std::runtime_error(
                                "Native Compute timestamp report backing revoked after GPU submission");
                        }
                        const u64 timestamp = core->GPU().GetTicks();
                        memory->Write<u64>(address + sizeof(u64), timestamp);
                        memory->Write<u64>(address, static_cast<u64>(payload));
                        const auto device =
                            memory->GpuToCpuAddress(address, sizeof(u32));
                        if (!device) {
                            throw std::runtime_error(
                                "Native Compute timestamp report lost CPU alias");
                        }
                        Service::Nvidia::Devices::NativeGpuProcessRegistry::
                            Instance().RecordGpuSemaphoreValue(
                                process_ticket, address, *device, payload);
                    } catch (...) {
#ifdef PS5_NATIVE
                        auto failure = std::current_exception();
                        Eden::RecordGpuFailure(failure);
                        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                            .ReportFault(channel);
#endif
                    }
                })) {
            pusher.FailNativeSubmission(
                "Native Compute timestamp requires strict Vulkan retirement");
        }
    }
}

// Native QMD3 PCAS: zero-grid commands may release real fences, but a
// nonempty GPU program cannot complete without its compute shader backend.
void Puller::ProcessNativeComputeQmd(DmaPusher& pusher, u32 method,
                                     u32 argument, u32 subchannel) {
    if (method == 0xae || (method == 0xaf && !(argument & 2)) ||
        (method == 0xb0 && (argument & 15) <= 1)) return;
    const GPUVAddr address =
        GPUVAddr{pusher.channel_state.payload->kepler_compute.regs.reg_array[0xad]} << 8;
    ProcessNativeComputeQmdAt(pusher, address, argument, subchannel, method);
}

void Puller::ProcessNativeComputeQmdAt(DmaPusher& pusher, GPUVAddr address,
                                       u32 argument, u32 subchannel, u32 method) {
    auto& registry = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
    const auto ticket = registry.CaptureTicket(&pusher.channel_state);
    const auto compute_ticket = registry.CaptureComputeTicket(
        &pusher.channel_state.payload->kepler_compute);
    auto session = registry.AcquireNativeQmdSession(&pusher.channel_state);
    if (!ticket || !compute_ticket ||
        !registry.IsComputeCurrent(
            &pusher.channel_state.payload->kepler_compute, *compute_ticket) ||
        ticket->process != compute_ticket->process ||
        ticket->generation != compute_ticket->generation ||
        ticket->channel_generation != compute_ticket->channel_generation ||
        !session || !pusher.rasterizer) {
        pusher.FailNativeSubmission("Native QMD3 has no authenticated GPU process or engine");
    }
    // Both PCAS and inline QMD3 reach this authenticated native launch.
    // Neither calls KeplerCompute's legacy launch; drop its upload history
    // without touching the actual DMA upload state or NS1 dispatch.
    pusher.channel_state.payload->kepler_compute.RetireNativeUploads();
    auto read = [&](u64 addr, Tegra::NativeQmdScheduler::Descriptor& data) {
        // Avoid passing an overflowing or non-49-bit GPU range to the
        // page-table walker, including dependent guest-supplied QMD VAs.
        constexpr u64 native_limit = u64{1} << 49;
        if (addr >= native_limit || sizeof(data) > native_limit - addr ||
            !pusher.memory_manager.IsFullyMappedRange(addr, sizeof(data)))
            return false;
        // QMD3 may be generated by a preceding Ampere compute/DMA command.
        // Unsafe reads bypass BufferCache/QueryCache downloads and can
        // snapshot an obsolete host copy, leaving guest dependencies stuck.
        // Use the same mapped, cache-coherent GMMU read as native shader
        // capture; it flushes the affected physical ranges before copying.
        // Do NOT wait on the GPU pusher's own queue or synthesize a fence.
        pusher.memory_manager.ReadBlock(addr, data.data(), sizeof(data));
        return true;
    };
    auto release = [&](u64 addr, u32 payload, u32 flags) {
        constexpr u64 native_limit = u64{1} << 49;
        // QMD V03_00 size 0 releases four words: payload plus a GPU timestamp.
        const bool four_words = (flags >> 30) == 0;
        const u64 span = four_words ? 16 : sizeof(u32);
        if (!addr || (addr & 3U) || addr >= native_limit ||
            span > native_limit - addr ||
            !pusher.memory_manager.IsFullyMappedRange(addr, span))
            return false;
        // A GMMU VA may be unmapped and reused for a different backing while
        // this dispatch is in flight. Pin its identity, not just VA residency.
        const auto* const backing = pusher.memory_manager.GetPointer(addr);
        if (!backing) return false;
        const auto* channel = &pusher.channel_state;
        auto* memory = &pusher.memory_manager;
        const auto process_ticket = ProcessTicket(*ticket);
        auto& process_registry =
            Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
        if (four_words) {
            if (!registry.IsCurrent(channel, *ticket) || !pusher.rasterizer)
                return false;
            const auto release_device =
                pusher.memory_manager.GpuToCpuAddress(addr, sizeof(u32));
            if (!release_device ||
                !process_registry.BeginGpuSemaphoreRelease(
                    process_ticket, addr, *release_device))
                return false;
            // QMD V03_00 size 0 writes its low payload word and a GPU
            // timestamp four words later. Queue the report first, then keep
            // a real GPU producer reservation until that fence retires so a
            // channel parked on this semaphore is not mistaken for CPU-blocked.
            try {
                pusher.rasterizer->Query(
                    addr, VideoCommon::QueryType::Payload,
                    VideoCommon::QueryPropertiesFlags::IsAFence |
                        VideoCommon::QueryPropertiesFlags::HasTimeout,
                    payload, 0);
            } catch (...) {
                process_registry.EndGpuSemaphoreRelease(
                    process_ticket, addr, *release_device);
                throw;
            }
            if (!QueueNativeSemaphoreRelease(pusher, process_ticket, addr, *release_device,
                [channel, memory, ticket = *ticket, process_ticket, addr, payload,
                 backing, release_device = *release_device] {
                    auto& process_registry =
                        Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
                    SCOPE_EXIT {
                        process_registry.EndGpuSemaphoreRelease(
                            process_ticket, addr, release_device);
                    };
                    try {
                        const auto& current =
                            Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
                        if (!current.IsCurrent(channel, ticket)) return;
                        if (!memory->IsFullyMappedRange(addr, 16U) ||
                            memory->GetPointer(addr) != backing) {
                            throw std::runtime_error(
                                "Native QMD3 four-word release backing revoked after GPU submission");
                        }
                        // QueryCache publishes the payload as the low word of
                        // the four-word report. Record provenance only after
                        // that real retirement wrote the requested value.
                        const u32 observed = memory->Read<u32>(addr);
                        if (observed == payload) {
                            process_registry.RecordGpuSemaphoreValue(
                                process_ticket, addr, release_device, observed);
                        }
                    } catch (...) {
#ifdef PS5_NATIVE
                        auto failure = std::current_exception();
                        Eden::RecordGpuFailure(failure);
                        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                            .ReportFault(channel);
#endif
                    }
                })) {
                return false;
            }
            return true;
        }
        const auto mirror =
            Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance()
                .SemaphoreMirrorAddress(process_ticket, addr);
        const auto* const mirror_backing =
            mirror ? pusher.memory_manager.GetPointer(*mirror) : nullptr;
        if (mirror &&
            (!pusher.memory_manager.IsFullyMappedRange(*mirror, sizeof(u32)) ||
             !mirror_backing))
            return false;
        const auto release_device =
            pusher.memory_manager.GpuToCpuAddress(addr, sizeof(u32));
        if (!release_device ||
            !process_registry.BeginGpuSemaphoreRelease(
                process_ticket, addr, *release_device))
            return false;
        if (!QueueNativeSemaphoreRelease(pusher, process_ticket, addr, *release_device,
            [channel, memory, ticket = *ticket, process_ticket, addr, payload,
             flags, backing, mirror, mirror_backing,
             release_device = *release_device] {
                auto& process_registry =
                    Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
                SCOPE_EXIT {
                    process_registry.EndGpuSemaphoreRelease(
                        process_ticket, addr, release_device);
                };
                // A QMD3 dispatch can already be accepted when this
                // completion callback runs. If guest memory disappears or
                // fails during Read/Write, latch the fatal worker error;
                // neither publish a guessed semaphore nor unwind Vulkan.
                try {
                    const auto& current =
                        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
                    if (!current.IsCurrent(channel, ticket)) return;
                    // Losing the guest completion backing AFTER a real
                    // vkCmdDispatch is not a successful GPU retirement.
                    // A silent return would strand dependent GPFIFO queues.
                    // Report the fatal epoch failure through the existing
                    // GPU-worker latch instead of fabricating the semaphore.
                    if (!memory->IsFullyMappedRange(addr, sizeof(u32)) ||
                        memory->GetPointer(addr) != backing ||
                        (mirror &&
                         (!memory->IsFullyMappedRange(*mirror, sizeof(u32)) ||
                          memory->GetPointer(*mirror) != mirror_backing))) {
                        throw std::runtime_error(
                            "Native QMD3 release backing revoked after GPU submission");
                    }
                    const bool reduction = (flags & (1u << 26)) != 0;
                    const bool combined =
                        reduction || (flags & (1u << 19)) != 0;
                    if (!PublishNativeSemaphoreWord(
                            *memory, process_ticket, addr, mirror, combined,
                            [payload, flags, reduction](u32 old_value) {
                                if (reduction)
                                    return Tegra::NativeComputeSemaphoreReduction(
                                        old_value, payload, (flags >> 20) & 7U,
                                        ((flags >> 24) & 3U) == 1U);
                                if (flags & (1u << 19))
                                    return std::max(old_value, payload);
                                return payload;
                            })) {
                        throw std::runtime_error(
                            "Native QMD3 semaphore mirror publication failed");
                    }
                } catch (...) {
#ifdef PS5_NATIVE
                    auto failure = std::current_exception();
                    Eden::RecordGpuFailure(failure);
                    Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance()
                        .ReportFault(channel);
#endif
                }
            })) {
            return false;
        }
        return true;
    };
    std::string_view error;
    {
        const std::scoped_lock lock{session->mutex};
        error = session->scheduler.Signal(
            address, argument, read, release,
            [&pusher, compute_ticket = *compute_ticket,
             channel_ticket = *ticket](const Tegra::NativeQmdScheduler::Descriptor& descriptor) {
                // Capture and verify a bounded native Ampere launch and
                // its guest GMMU spans. The eventual backend must still
                // compile, bind, submit and fence the real shader; never
                // report completion for a prepared-only launch.
                const auto launch = Tegra::DecodeNativeComputeLaunch(descriptor);
                const bool mapped = launch && Tegra::NativeComputeLaunchMapped(
                    *launch, [&pusher](u64 address, std::size_t bytes) {
                        return pusher.memory_manager.IsFullyMappedRange(address, bytes);
                    });
                // A QMD3 release uses MemoryManager::Write<u32>, which
                // resolves a CPU-backed pointer even if the 49-bit GMMU
                // span itself is resident. A GPU-only target cannot satisfy
                // that callback: refuse it BEFORE vkCmdDispatch, not after
                // an irreversible shader submission and blocked guest queue.
                const bool release_targets_mapped =
                    Tegra::NativeQmdReleaseTargetsMapped(
                        descriptor, [&pusher](u64 address, std::size_t bytes) {
                            return pusher.memory_manager.IsFullyMappedRange(address, bytes) &&
                                   pusher.memory_manager.GetPointer(address) != nullptr;
                        });
                // The shader bridge can be switched off during host
                // preflight; still compile the same shared source with
                // -Werror=unused-but-set-variable under either definition.
                (void)release_targets_mapped;
#ifdef PS5_NATIVE
                static std::atomic<unsigned> attempts{0};
                const auto n = attempts.fetch_add(1, std::memory_order_relaxed) + 1;
                const bool sample = n <= 32 || (n & (n - 1)) == 0;
                // Do not invoke CaptureNativeComputeShader here for sampled
                // diagnostics: DispatchNativeCompute authenticates and
                // translates the same QMD3 program below, with real Vulkan
                // submission and channel-epoch admission. Double capture
                // previously repeated GMMU readback and cache lookup on
                // the critical GPU worker path without contributing a
                // frame, fence, or distinct validation.
                if (!mapped || !release_targets_mapped) {
                    static std::atomic<unsigned> prepare_rejects{0};
                    const auto r = prepare_rejects.fetch_add(
                                       1, std::memory_order_relaxed) + 1;
                    if (r <= 32 || (r & (r - 1)) == 0)
                        std::fprintf(stderr,
                            "EDEN_NS2_COMPUTE_PREPARE_REJECTED count=%u attempt=%u mapped=%u release_targets=%u program=%llx\n",
                            r, n, static_cast<unsigned>(mapped),
                            static_cast<unsigned>(release_targets_mapped),
                            static_cast<unsigned long long>(
                                launch ? launch->program_address : 0));
                }
#else
                (void)mapped;
                (void)release_targets_mapped;
                (void)compute_ticket;
                (void)channel_ticket;
#endif
#ifdef PS5_NATIVE
                if (mapped && release_targets_mapped) {
                    // This is the only native QMD3 -> rasterizer handoff.
                    // Do not treat a valid capture as a submitted shader, and
                    // never expose dependent releases for a retired GPU epoch.
                    auto& live_registry =
                        Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
                    if (!live_registry.IsCurrent(&pusher.channel_state, channel_ticket) ||
                        !live_registry.IsComputeCurrent(
                            &pusher.channel_state.payload->kepler_compute, compute_ticket))
                        return false;
                    const bool accepted =
                        pusher.rasterizer->DispatchNativeCompute(*launch);
                    unsigned reject_count = 0;
                    if (!accepted) {
                        static std::atomic<unsigned> dispatch_rejects{0};
                        reject_count = dispatch_rejects.fetch_add(
                                           1, std::memory_order_relaxed) + 1;
                    }
                    if (sample || (!accepted &&
                                  (reject_count <= 32 ||
                                   (reject_count & (reject_count - 1)) == 0)))
                        std::fprintf(stderr,
                            "EDEN_NS2_COMPUTE_DISPATCH count=%u accepted=%u reject=%u program=%llx grid=%u,%u,%u block=%u,%u,%u shared=%u\n",
                            n, static_cast<unsigned>(accepted), reject_count,
                            static_cast<unsigned long long>(launch->program_address),
                            launch->grid[0], launch->grid[1], launch->grid[2],
                            launch->block[0], launch->block[1], launch->block[2],
                            launch->shared_bytes);
                    return accepted;
                }
#endif
                return false;
            });
    }
    if (!error.empty()) {
        if (error == "unsupported QMD release format") {
            // Upstream Eglantine skips only this release slot: the shader was
            // dispatched, the other slots and the dependent QMD ran. Do not
            // retire the whole native worker for a skipped slot (Orbitals #400).
            LOG_WARNING(HW_GPU, "Native QMD3 release slot skipped: {}", error);
#ifdef PS5_NATIVE
            static std::atomic<unsigned> skipped{0};
            const auto n = skipped.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 16 || (n & (n - 1)) == 0)
                std::fprintf(stderr,
                             "EDEN_NS2_COMPUTE_QMD_RELEASE_SKIPPED count=%u address=%llx\n",
                             n, static_cast<unsigned long long>(address));
#endif
            return;
        }
#ifdef PS5_NATIVE
        static std::atomic<unsigned> refused{0};
        const auto n = refused.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 32 || (n & (n - 1)) == 0)
            std::fprintf(stderr,
                         "EDEN_NS2_COMPUTE_QMD_UNSUPPORTED count=%u sub=%u method=%03x address=%llx reason=%.*s\n",
                         n, static_cast<unsigned>(subchannel),
                         static_cast<unsigned>(method),
                         static_cast<unsigned long long>(address),
                         static_cast<int>(error.size()), error.data());
#endif
        LOG_ERROR(HW_GPU, "Native QMD3 rejected: {}", error);
        // Returning normally would allow the GPFIFO worker to signal its
        // completed-queue fence even when the nonempty QMD's shader was
        // refused BEFORE vkCmdDispatch. Preserve the detailed diagnostic
        // above, then retire the native worker through its existing fatal
        // error path. No synthetic guest completion or NS1 fallback.
        pusher.FailNativeSubmission("Native QMD3 dispatch was not executed");
    }
}

/// Calls a GPU engine method.
void Puller::CallEngineMethod(DmaPusher& dma_pusher, const MethodCall& method_call) {
    const EngineID engine = bound_engines[method_call.subchannel];
    if (engine == static_cast<EngineID>(0xc797)) {
        CallNative3D(dma_pusher,method_call.method,
                     std::span<const u32>{&method_call.argument,1},
                     method_call.IsLastCall());
        return;
    }
    if (engine == static_cast<EngineID>(0xc7c0)) {
        if (!Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            UNIMPLEMENTED_MSG("Ampere compute command on non-native channel");
            return;
        }
        CallNativeCompute(dma_pusher, method_call.method,
                          std::span<const u32>{&method_call.argument, 1},
                          method_call.IsLastCall(), method_call.subchannel);
        return;
    }
    if (engine == static_cast<EngineID>(0xc7b5)) {
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            dma_pusher.channel_state.payload->maxwell_dma.CallMethod(
                dma_pusher.system, method_call.method, method_call.argument,
                method_call.IsLastCall());
        } else {
            UNIMPLEMENTED_MSG("Ampere DMA method on a non-native GPU channel");
        }
        return;
    }
    switch (engine) {
    case EngineID::FERMI_TWOD_A:
        dma_pusher.channel_state.payload->fermi_2d.CallMethod(dma_pusher.system, method_call.method, method_call.argument, method_call.IsLastCall());
        break;
    case EngineID::MAXWELL_B:
        dma_pusher.channel_state.payload->maxwell_3d.CallMethod(dma_pusher.system, method_call.method, method_call.argument, method_call.IsLastCall());
        break;
    case EngineID::KEPLER_COMPUTE_B:
        dma_pusher.channel_state.payload->kepler_compute.CallMethod(dma_pusher.system, method_call.method, method_call.argument, method_call.IsLastCall());
        break;
    case EngineID::MAXWELL_DMA_COPY_A:
        dma_pusher.channel_state.payload->maxwell_dma.CallMethod(dma_pusher.system, method_call.method, method_call.argument, method_call.IsLastCall());
        break;
    case EngineID::KEPLER_INLINE_TO_MEMORY_B:
        dma_pusher.channel_state.payload->kepler_memory.CallMethod(dma_pusher.system, method_call.method, method_call.argument, method_call.IsLastCall());
        break;
    case EngineID::NV01_TIMER:
        dma_pusher.channel_state.payload->nv01_timer.CallMethod(dma_pusher.system, method_call.method, method_call.argument, method_call.IsLastCall());
        break;
    default:
        UNIMPLEMENTED_MSG("Unimplemented engine");
        break;
    }
}

/// Calls a GPU engine multivalue method.
void Puller::CallEngineMultiMethod(DmaPusher& dma_pusher, u32 method, u32 subchannel, const u32* base_start, u32 amount, u32 methods_pending) {
    const EngineID engine = bound_engines[subchannel];
    if (engine == static_cast<EngineID>(0xc797)) {
        CallNative3D(dma_pusher,method,
                     std::span<const u32>{base_start,amount},
                     amount==methods_pending);
        return;
    }
    if (engine == static_cast<EngineID>(0xc7c0)) {
        if (!Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            UNIMPLEMENTED_MSG("Ampere compute multimethod on non-native channel");
            return;
        }
        // GPFIFO CommandHeader::arg_count is 13 bits (up to 0x1fff words).
        // A 4096-word cap rejected legal larger C7C0 MME code uploads before
        // PushCode could validate their actual code-RAM bounds. Keep a hard
        // packet-size/null-data stop here; the separate macro execution FIFO
        // and 96-bit code RAM retain their own stricter bounds.
        constexpr u32 MaxNativeGpMethodWords = (1u << 13) - 1u;
        if ((amount && !base_start) || amount > MaxNativeGpMethodWords) {
            // Malformed native submissions must never publish a guest fence.
            dma_pusher.FailNativeSubmission("Native Ampere Compute multiword payload invalid");
        }
        CallNativeCompute(dma_pusher, method,
                          std::span<const u32>{base_start, amount},
                          amount == methods_pending, subchannel);
        return;
    }
    if (engine == static_cast<EngineID>(0xc7b5)) {
        if (Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance().IsNative(
                &dma_pusher.channel_state)) {
            dma_pusher.channel_state.payload->maxwell_dma.CallMultiMethod(
                dma_pusher.system, method, base_start, amount, methods_pending);
        } else {
            UNIMPLEMENTED_MSG("Ampere DMA multimethod on a non-native GPU channel");
        }
        return;
    }
    switch (engine) {
    case EngineID::FERMI_TWOD_A:
        dma_pusher.channel_state.payload->fermi_2d.CallMultiMethod(dma_pusher.system, method, base_start, amount, methods_pending);
        break;
    case EngineID::MAXWELL_B:
        dma_pusher.channel_state.payload->maxwell_3d.CallMultiMethod(dma_pusher.system, method, base_start, amount, methods_pending);
        break;
    case EngineID::KEPLER_COMPUTE_B:
        dma_pusher.channel_state.payload->kepler_compute.CallMultiMethod(dma_pusher.system, method, base_start, amount, methods_pending);
        break;
    case EngineID::MAXWELL_DMA_COPY_A:
        dma_pusher.channel_state.payload->maxwell_dma.CallMultiMethod(dma_pusher.system, method, base_start, amount, methods_pending);
        break;
    case EngineID::KEPLER_INLINE_TO_MEMORY_B:
        dma_pusher.channel_state.payload->kepler_memory.CallMultiMethod(dma_pusher.system, method, base_start, amount, methods_pending);
        break;
    case EngineID::NV01_TIMER:
        dma_pusher.channel_state.payload->nv01_timer.CallMultiMethod(dma_pusher.system, method, base_start, amount, methods_pending);
        break;
    default:
        UNIMPLEMENTED_MSG("Unimplemented engine");
        break;
    }
}

/// Calls a GPU method.
void Puller::CallMethod(DmaPusher& dma_pusher, const MethodCall& method_call) {
    LOG_TRACE(HW_GPU, "Processing method {:08X} on subchannel {}", method_call.method, method_call.subchannel);
    ASSERT(method_call.subchannel < bound_engines.size());

    if (ExecuteMethodOnEngine(dma_pusher, method_call.method)) {
        CallEngineMethod(dma_pusher, method_call);
    } else {
        CallPullerMethod(dma_pusher, method_call);
    }
}

/// Calls a GPU multivalue method.
void Puller::CallMultiMethod(DmaPusher& dma_pusher, u32 method, u32 subchannel, const u32* base_start, u32 amount, u32 methods_pending) {
    LOG_TRACE(HW_GPU, "Processing method {:08X} on subchannel {}", method, subchannel);
    ASSERT(subchannel < bound_engines.size());
    if (ExecuteMethodOnEngine(dma_pusher, method)) {
        CallEngineMultiMethod(dma_pusher, method, subchannel, base_start, amount, methods_pending);
    } else {
        for (u32 i = 0; i < amount; i++) {
            CallPullerMethod(dma_pusher, MethodCall{
                method,
                base_start[i],
                subchannel,
                methods_pending - i,
            });
        }
    }
}

/// Determines where the method should be executed.
[[nodiscard]] bool Puller::ExecuteMethodOnEngine(DmaPusher& dma_pusher, u32 method) {
    const auto buffer_method = BufferMethods(method);
    return buffer_method >= BufferMethods::NonPullerMethods;
}

} // namespace Tegra::Engines
