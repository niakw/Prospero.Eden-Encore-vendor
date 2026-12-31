// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include "performance.h"
#include "image_pages.h"
#include "buffer_pages.h"
#include "dev_vulkan.h"
#include "diagnostics.h"
#include <filesystem>
#include "buffer_write_ahead.h"
#include <array>
#include <memory>
#include <limits>
#include <mutex>
#include <optional>

#include <fmt/format.h>

#include "video_core/renderer_vulkan/renderer_vulkan.h"

#include "common/assert.h"
#include "common/logging.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#include "video_core/buffer_cache/buffer_cache.h"
#include "video_core/gpu_logging/gpu_logging.h"
#include "video_core/gpu_thread.h"
#include "video_core/control/channel_state.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/engines/kepler_compute.h"
#include "video_core/engines/maxwell_3d.h"
#include "video_core/host1x/gpu_device_memory_manager.h"
#include "video_core/renderer_vulkan/blit_image.h"
#include "video_core/renderer_vulkan/fixed_pipeline_state.h"
#include "video_core/renderer_vulkan/maxwell_to_vk.h"
#include "video_core/renderer_vulkan/vk_buffer_cache.h"
#include "video_core/renderer_vulkan/vk_compute_pipeline.h"
#include "video_core/renderer_vulkan/vk_descriptor_pool.h"
#include "video_core/renderer_vulkan/vk_pipeline_cache.h"
#include "video_core/renderer_vulkan/vk_query_cache.h"
#include "video_core/renderer_vulkan/vk_rasterizer.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/renderer_vulkan/vk_state_tracker.h"
#include "video_core/renderer_vulkan/vk_texture_cache.h"
#include "video_core/renderer_vulkan/vk_update_descriptor.h"
#include "video_core/shader_cache.h"
#include "video_core/texture_cache/texture_cache_base.h"
#include "video_core/vulkan_common/vulkan_device.h"
#include "video_core/vulkan_common/vulkan_wrapper.h"

#ifdef PS5_NATIVE
#include <stdexcept>
#include "common/cityhash.h"
#include "core/hle/service/nvdrv/devices/native_gpu_channel_registry.h"
#include "shader_recompiler/frontend/ampere/capture.h"
#include "shader_recompiler/frontend/ampere/maxwell_environment.h"
#include "shader_recompiler/frontend/ampere/native_graphics_stage_policy.h"
#include "shader_recompiler/frontend/ampere/native_qmd_compute_environment.h"
#include "shader_recompiler/frontend/ampere/renderer_spirv_bridge.h"
#include "video_core/native_graphics_cbuf_bounds.h"
#include "video_core/native_indirect_reset.h"
#include "video_core/native_qmd.h"
#include "video_core/native_shader_capture.h"
#include "video_core/texture_cache/format_lookup_table.h"
#include "video_core/texture_cache/image_info.h"
#include "video_core/texture_cache/util.h"
#include <cstring>
#endif

namespace Vulkan {

using Maxwell = Tegra::Engines::Maxwell3D::Regs;
using VideoCommon::ImageViewId;
using VideoCommon::ImageViewType;


namespace {
#ifdef PS5_NATIVE
// A native TIC/TSC snapshot can read GPU memory while holding the common
// TextureCache mutex. GPU ReadBlock flushes registered image pages through
// RasterizerVulkan::FlushRegion, which must not lock that same mutex twice.
// Thread-local scope is armed only after the outer mutex is acquired.
thread_local const RasterizerVulkan* native_texture_read_lock_owner{};
struct NativeTextureReadLockScope {
    const RasterizerVulkan* previous;
    explicit NativeTextureReadLockScope(const RasterizerVulkan* owner) noexcept
        : previous{native_texture_read_lock_owner} {
        native_texture_read_lock_owner = owner;
    }
    ~NativeTextureReadLockScope() {
        native_texture_read_lock_owner = previous;
    }
    NativeTextureReadLockScope(const NativeTextureReadLockScope&) = delete;
    NativeTextureReadLockScope& operator=(const NativeTextureReadLockScope&) = delete;
};
#endif
struct DrawParams {
    u32 base_instance;
    u32 num_instances;
    u32 base_vertex;
    u32 num_vertices;
    u32 first_index;
    bool is_indexed;
};

VkViewport GetViewportState(const Device& device, const Maxwell& regs, size_t index, float scale) {
    const auto& src = regs.viewport_transform[index];
    const auto conv = [scale](float value) {
        float new_value = value * scale;
        if (scale < 1.0f) {
            const bool sign = std::signbit(value);
            new_value = std::round(std::abs(new_value));
            new_value = sign ? -new_value : new_value;
        }
        return new_value;
    };
    const float x = conv(src.translate_x - src.scale_x);
    const float width = conv(src.scale_x * 2.0f);
    float y = conv(src.translate_y - src.scale_y);
    float height = conv(src.scale_y * 2.0f);

    const bool lower_left = regs.window_origin.mode != Maxwell::WindowOrigin::Mode::UpperLeft;
    const bool y_negate = !device.IsNvViewportSwizzleSupported() &&
                          src.swizzle.y == Maxwell::ViewportSwizzle::NegativeY;

    if (lower_left) {
        // Flip by surface clip height
        y += conv(static_cast<f32>(regs.surface_clip.height));
        height = -height;
    }

    if (y_negate) {
        // Flip by viewport height
        y += height;
        height = -height;
    }

    const float reduce_z = regs.depth_mode == Maxwell::DepthMode::MinusOneToOne ? 1.0f : 0.0f;
    VkViewport viewport{
        .x = x,
        .y = y,
        .width = width != 0.0f ? width : 1.0f,
        .height = height != 0.0f ? height : 1.0f,
        .minDepth = src.translate_z - src.scale_z * reduce_z,
        .maxDepth = src.translate_z + src.scale_z,
    };
    if (!device.IsExtDepthRangeUnrestrictedSupported()) {
        viewport.minDepth = std::clamp(viewport.minDepth, 0.0f, 1.0f);
        viewport.maxDepth = std::clamp(viewport.maxDepth, 0.0f, 1.0f);
    }
    return viewport;
}

VkRect2D GetScissorState(const Maxwell& regs, size_t index, u32 up_scale = 1, u32 down_shift = 0) {
    const auto& src = regs.scissor_test[index];
    VkRect2D scissor{};
    // Handle guest scissor extremes without wrapping signed coordinate
    // differences. Preserve the existing 32-bit results on ordinary draws.
    const auto bounded_s32 = [](s64 value) -> s32 {
        return static_cast<s32>((std::clamp)(
            value, static_cast<s64>(std::numeric_limits<s32>::min()),
            static_cast<s64>(std::numeric_limits<s32>::max())));
    };
    const auto scale_up = [&](s32 value) -> s32 {
        if (value == 0) {
            return 0;
        }
        const s64 scaled = static_cast<s64>(value) * static_cast<s64>(up_scale);
        if (scaled >= std::numeric_limits<s32>::min() &&
            scaled <= std::numeric_limits<s32>::max() && down_shift < 32) {
            // Preserve pinned behavior: up_scale is unsigned, so the old
            // value * up_scale and right shift operated on unsigned bits,
            // even for negative guest coordinates. Sign-shifting would change
            // otherwise valid clipping rectangles.
            const u32 bits = static_cast<u32>(value) * up_scale;
            const s32 as_i32 = static_cast<s32>(bits);
            const s64 adjustment = (up_scale >> down_shift) == 0 ? as_i32 % 2 : 0;
            const s64 shifted = static_cast<s32>(bits >> down_shift);
            return bounded_s32(value < 0 ? (std::min)(shifted - adjustment, s64{-1})
                                         : (std::max)(shifted + adjustment, s64{1}));
        }
        // Wide fallback for overflow-prone guest data or an oversized shift.
        const u32 shift = (std::min)(down_shift, 63U);
        const s64 adjustment = (down_shift >= 32 || (up_scale >> down_shift) == 0)
                                   ? scaled % 2 : 0;
        const s64 shifted = scaled >> shift;
        return bounded_s32(value < 0 ? (std::min)(shifted - adjustment, s64{-1})
                                     : (std::max)(shifted + adjustment, s64{1}));
    };

    const bool lower_left = regs.window_origin.mode != Maxwell::WindowOrigin::Mode::UpperLeft;
    const s32 clip_height = regs.surface_clip.height;

    // Flip coordinates without signed overflow before clamping to the render area.
    s32 min_y = lower_left
                    ? bounded_s32(static_cast<s64>(clip_height) - src.max_y)
                    : src.min_y.Value();
    s32 max_y = lower_left
                    ? bounded_s32(static_cast<s64>(clip_height) - src.min_y)
                    : src.max_y.Value();

    // Bound to render area
    min_y = (std::max)(min_y, 0);
    max_y = (std::max)(max_y, 0);

    if (src.enable) {
        scissor.offset.x = scale_up(src.min_x);
        scissor.offset.y = scale_up(min_y);
        scissor.extent.width =
            scale_up(bounded_s32(static_cast<s64>(src.max_x) - src.min_x));
        scissor.extent.height =
            scale_up(bounded_s32(static_cast<s64>(max_y) - min_y));
    } else {
        scissor.offset.x = 0;
        scissor.offset.y = 0;
        scissor.extent.width = (std::numeric_limits<s32>::max)();
        scissor.extent.height = (std::numeric_limits<s32>::max)();
    }
    return scissor;
}

DrawParams MakeDrawParams(const Tegra::Engines::Maxwell3D::DrawManager::State& draw_state, u32 num_instances, bool is_indexed) {
    DrawParams params{
        .base_instance = draw_state.base_instance,
        .num_instances = num_instances,
        .base_vertex = is_indexed ? draw_state.base_index : draw_state.vertex_buffer.first,
        .num_vertices = is_indexed ? draw_state.index_buffer.count : draw_state.vertex_buffer.count,
        .first_index = is_indexed ? draw_state.index_buffer.first : 0,
        .is_indexed = is_indexed,
    };
    if (draw_state.topology == Maxwell::PrimitiveTopology::Quads ||
        draw_state.topology == Maxwell::PrimitiveTopology::QuadStrip) {
        const u64 expanded = QuadTriangleIndexCount(params.num_vertices,
            draw_state.topology == Maxwell::PrimitiveTopology::QuadStrip);
        const bool array_overflow = !is_indexed &&
            u64{draw_state.vertex_buffer.first} + draw_state.vertex_buffer.count > ~u32{0};
        params.num_vertices = expanded <= ~u32{0} && !array_overflow ?
            static_cast<u32>(expanded) : 0;
        // The converted indexed stream starts at zero. Its values remain
        // guest indices; Vulkan applies the guest baseVertex exactly once.
        // Array LUTs still contain absolute vertex indices.
        params.first_index = 0;
        if (!is_indexed) params.base_vertex = 0;
        params.is_indexed = true;
    }
    return params;
}

bool SupportsPrimitiveRestart(VkPrimitiveTopology topology) {
    switch (topology) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST:
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST:
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY:
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY:
    case VK_PRIMITIVE_TOPOLOGY_PATCH_LIST:
        return false;
    default:
        return true;
    }
}

bool IsPrimitiveRestartSupported(const Device& device, VkPrimitiveTopology topology) {
    return ((topology != VK_PRIMITIVE_TOPOLOGY_PATCH_LIST &&
             device.IsTopologyListPrimitiveRestartSupported()) ||
            SupportsPrimitiveRestart(topology) ||
            (topology == VK_PRIMITIVE_TOPOLOGY_PATCH_LIST &&
             device.IsPatchListPrimitiveRestartSupported()));
}
} // Anonymous namespace

RasterizerVulkan::RasterizerVulkan(Core::Frontend::EmuWindow& emu_window_, Tegra::GPU& gpu_,
                                   Tegra::MaxwellDeviceMemoryManager& device_memory_,
                                   const Device& device_, MemoryAllocator& memory_allocator_,
                                   StateTracker& state_tracker_, Scheduler& scheduler_)
    : gpu{gpu_}, device_memory{device_memory_}, device{device_},
      memory_allocator{memory_allocator_}, state_tracker{state_tracker_}, scheduler{scheduler_},
      staging_pool(device, memory_allocator, scheduler), descriptor_pool(device, scheduler),
      guest_descriptor_queue(device, UpdateDescriptorQueue::GUEST_FRAME_PAYLOAD_SIZE,
                             device.IsExtDescriptorBufferSupported()),
      compute_pass_descriptor_queue(device, UpdateDescriptorQueue::COMPUTE_FRAME_PAYLOAD_SIZE),
      descriptor_buffer_ring(device, memory_allocator),
      blit_image(device, scheduler, state_tracker, descriptor_pool), render_pass_cache(device),
      texture_cache_runtime{
          device,     scheduler,         memory_allocator, staging_pool,
          blit_image, render_pass_cache, descriptor_pool,  compute_pass_descriptor_queue},
      texture_cache(texture_cache_runtime, device_memory),
      buffer_cache_runtime(device, memory_allocator, scheduler, staging_pool,
                           guest_descriptor_queue, compute_pass_descriptor_queue, descriptor_pool),
      buffer_cache(device_memory, buffer_cache_runtime),
      query_cache_runtime(this, device_memory, buffer_cache, device, memory_allocator, scheduler,
                          staging_pool, compute_pass_descriptor_queue, descriptor_pool, texture_cache),
      query_cache(gpu, *this, device_memory, query_cache_runtime),
      pipeline_cache(device_memory, device, scheduler, descriptor_pool, guest_descriptor_queue,
                     descriptor_buffer_ring, render_pass_cache, buffer_cache, texture_cache,
                     gpu.ShaderNotify()),
      accelerate_dma(buffer_cache, texture_cache, scheduler, gpu_memory),
      fence_manager(*this, gpu, texture_cache, buffer_cache, query_cache, device, scheduler) {
    scheduler.SetQueryCache(query_cache);
    buffer_cache.SetPendingCpuWrites(
        [this](const std::function<void(DAddr, size_t)>& callback) {
            gpu.ForEachPendingCpuWrite(callback);
        });
#ifdef PS5_NATIVE
    native_compute_device_limits = device.GetPhysical().GetProperties().limits;
#endif
}

RasterizerVulkan::~RasterizerVulkan() {
    // QueryCache has a shorter lifetime than BufferCache. BufferCache::~
    // triggers a final scheduler.Finish() AFTER QueryCache is destroyed.
    // Drain outstanding queries while alive, then revoke the borrowed pointer
    // to prevent the shutdown path from reading freed QueryCache storage.
    scheduler.WaitWorker();
    scheduler.Finish();
    scheduler.ClearQueryCache();
}

namespace {
// GPU thread only: the pipeline PrepareDraw refreshed for the draw in progress.
GraphicsPipeline* prepared_pipeline = nullptr;
// The pipeline of the last prepared draw, for the development fault probe.
GraphicsPipeline* probe_pipeline = nullptr;
u32 RequestedNativeMsaaSamples() {
#ifdef PS5_NATIVE
    // The PS5 graphics-enum overlay extends the reviewed upstream AA ABI.
    // Desktop Eden does not have Msaa2/4/8/16 in Settings::AntiAliasing.
    // Never refer to those console-only enum values on the Linux host.
    // The launcher keeps 0-3 identical for all existing user presets;
    // MSAA 2/4/8/16 are the new AA menu indices 4-7.
    switch (Settings::values.anti_aliasing.GetValue()) {
    case Settings::AntiAliasing::Msaa2: return 2;
    case Settings::AntiAliasing::Msaa4: return 4;
    case Settings::AntiAliasing::Msaa8: return 8;
    case Settings::AntiAliasing::Msaa16: return 16;
    default: return 0;
    }
#else
    // Never enable the PS5-specific shadow path from a desktop profile.
    return 0;
#endif
}
#ifdef PS5_NATIVE
void R08DrawDiag(std::atomic<u32>& counter, const char* line) {
    const u32 n = counter.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 8 || (n & (n - 1)) == 0) {
        std::fprintf(stderr, "%s count=%u\n", line, n);
    }
    std::fflush(stderr);
}
#endif
bool SyncProbeActive() {
    static unsigned poll = 0;
    static bool active = false;
    if (!active && ::Eden::DevVulkan::trace_pipelines && (++poll & 255) == 0)
        active = std::filesystem::exists("/app0/sync-draws.txt");
    return active;
}
void SyncProbe(Scheduler& scheduler, const char* kind, const void* pipeline) {
    if (!SyncProbeActive()) return;
    static unsigned long long sequence = 0;
    char text[96];
    std::snprintf(text, sizeof(text), "%s #%llu p=%p", kind, ++sequence, pipeline);
    ::Eden::Report("sync", text);
    scheduler.Finish();
}
} // namespace

template <typename Func>
void RasterizerVulkan::PrepareDraw(bool is_indexed, std::optional<u32> mesh_group_count,
                                    Func&& draw_func) {

    SCOPE_EXIT {
        gpu.TickWork();
    };
#ifdef PS5_NATIVE
    struct DrawDiagState {
        u32 stage{};
        u32 pipeline_present{};
        bool dispatched{};
    };
    DrawDiagState draw_diag{};
    SCOPE_EXIT {
        if (!draw_diag.dispatched) {
            static std::atomic<u32> drop_trace{};
            char line[224];
            std::snprintf(line, sizeof(line),
                "EDEN_R08_DRAW_DROP stage=%u pipeline=%u indexed=%u mesh=%u mesh_count=%u",
                static_cast<unsigned>(draw_diag.stage),
                static_cast<unsigned>(draw_diag.pipeline_present),
                is_indexed ? 1u : 0u, mesh_draw ? 1u : 0u,
                mesh_group_count ? static_cast<unsigned>(*mesh_group_count) : 0u);
            R08DrawDiag(drop_trace, line);
        }
    };
#endif
    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed))
        ::Eden::Performance::rasterizer_draw.calls.fetch_add(1, std::memory_order_relaxed);
    FlushWork();
#ifdef PS5_NATIVE
    // Pre-dispatch a nearly full command chunk before cache acquisition.
    // This is an ordinary FIFO dispatch, NOT a fence wait.
    if (scheduler.PreflightDrawCommands() &&
        ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)) {
        ::Eden::Performance::scheduler_preflight_dispatches.fetch_add(
            1, std::memory_order_relaxed);
    }
#endif
    gpu_memory->FlushCaching();
    VkSampleCountFlagBits native_samples = VK_SAMPLE_COUNT_1_BIT;
    // Only the very next GPU draw after a verified full guest colour clear
    // may start a shadow; compute/transfer commands invalidate that proof.
    if (native_msaa_clear) {
        auto& candidate = *native_msaa_clear;
        const u32 user_samples = RequestedNativeMsaaSamples();
        const bool requested = user_samples == 2 || user_samples == 4 ||
                               user_samples == 8 || user_samples == 16;
        if (!requested) {
            native_msaa_clear.reset();
        } else if (candidate.started) {
            if (candidate.prepared && native_msaa_shadow &&
                scheduler.IsNativeColorResolveActive(candidate.prepared->render_pass,
                                                     candidate.prepared->framebuffer) &&
                static_cast<u32>(candidate.prepared->samples) == user_samples) {
                native_samples = candidate.prepared->samples;
            } else {
                // Never restart a clear after an unrelated operation already
                // ended and resolved this frame's transient shadow.
                native_msaa_clear.reset();
            }
        } else if (candidate.command_serial == scheduler.RecordedCommandSerial() &&
                   texture_cache_runtime.CanReportMemoryUsage()) {
            const u64 total = texture_cache_runtime.GetDeviceLocalMemory();
            const u64 used = texture_cache_runtime.GetDeviceMemoryUsage();
            constexpr u64 reserve = 256ull << 20;
            const u64 free = total > used && total - used > reserve ?
                             (total - used - reserve) / 2 : 0;
            const auto limits = device.GetPhysical().GetProperties().limits;
            const Eden::Graphics::MsaaForce::Limits verified{
                .vulkan=true,
                .framebuffer_color_sample_bits=limits.framebufferColorSampleCounts,
                .framebuffer_depth_sample_bits=limits.framebufferDepthSampleCounts,
                .color_format_sample_bits=limits.framebufferColorSampleCounts,
                .depth_format_sample_bits=0,
                .max_framebuffer_width=limits.maxFramebufferWidth,
                .max_framebuffer_height=limits.maxFramebufferHeight,
                .free_transient_bytes=free,
            };
            const auto& target = candidate.target;
            const Eden::Graphics::MsaaForce::GuestPass guest{
                .width=target.extent.width, .height=target.extent.height,
                .guest_samples=1, .color_bytes_per_pixel=16,
                .depth_bytes_per_pixel=0, .render_target_count=1,
                .uses_depth=false, .multisample_guest_reads=false,
                .storage_or_alias_attachments=false,
            };
            if (!native_msaa_shadow) {
                native_msaa_shadow = std::make_unique<MsaaColorClearShadowPass>(
                    device, scheduler, memory_allocator, render_pass_cache);
            }
            candidate.prepared = native_msaa_shadow->TryPrepare(
                target, static_cast<Eden::Graphics::MsaaForce::Requested>(user_samples),
                guest, verified);
            if (candidate.prepared) {
                native_samples = candidate.prepared->samples;
            } else {
                native_msaa_clear.reset();
            }
        } else {
            native_msaa_clear.reset();
        }
    }
    const auto select_pipeline = [&]() -> GraphicsPipeline* {
        if (native_samples != VK_SAMPLE_COUNT_1_BIT) {
            if (GraphicsPipeline* forced =
                    pipeline_cache.CurrentGraphicsPipelineForMsaa(native_samples)) {
                return forced;
            }
            native_samples = VK_SAMPLE_COUNT_1_BIT;
            native_msaa_clear.reset();
        }
        return pipeline_cache.CurrentGraphicsPipeline();
    };
    GraphicsPipeline* pipeline{select_pipeline()};
    if (!pipeline) {
        ::Eden::Performance::RecordGraphicsDrawDrop(
            ::Eden::Performance::GraphicsDrawDrop::NoPipeline);
        return;
    }
#ifdef PS5_NATIVE
    // Select the actual shader first: the old 1024-entry preflight could
    // wait for the GPU worker even when this pipeline writes zero descriptors.
    // Never hold guest cache locks while waiting. The worker may publish guest
    // remaps and change the selected pipeline, so reselect after a real drain.
    bool initial_descriptor_drain = false;
    if (pipeline->HasDescriptorEntries() &&
        guest_descriptor_queue.PreflightGuestDraw([this] { scheduler.WaitWorker(); },
                                                pipeline->DescriptorEntryReservation())) {
        initial_descriptor_drain = true;
        gpu_memory->FlushCaching();
        pipeline = select_pipeline();
        if (!pipeline) {
            ::Eden::Performance::RecordGraphicsDrawDrop(
                ::Eden::Performance::GraphicsDrawDrop::NoPipeline);
            return;
        }
    }
#endif
#ifdef PS5_NATIVE
    for (unsigned preflight = 0; preflight != 2; ++preflight) {
        // The initial exact-capacity check already passed without a drain.
        // Without a worker wait there was no shader reselection, so a second
        // identical capacity probe cannot change its answer on this draw.
        if (preflight == 0 && !initial_descriptor_drain) break;
        if (!pipeline->HasDescriptorEntries() ||
            !guest_descriptor_queue.PreflightExactGuestDraw(
                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation()))
            break;
        gpu_memory->FlushCaching();
        pipeline = select_pipeline();
        if (!pipeline) {
            ::Eden::Performance::RecordGraphicsDrawDrop(
                ::Eden::Performance::GraphicsDrawDrop::NoPipeline);
            return;
        }
    }
#endif
#ifdef PS5_NATIVE
    // Waiting on an eight-frame-old descriptor buffer GPU fence here keeps
    // guest texture writes unblocked while the Vulkan GPU owner waits.
    if (pipeline->CanUseDescriptorBuffer() &&
        descriptor_buffer_ring.PreflightFrameReuse(scheduler)) {
        // The frame fence can expose pending guest invalidations. Recheck
        // shader identity before using the pipeline under both cache locks.
        gpu_memory->FlushCaching();
        pipeline = select_pipeline();
        if (!pipeline) {
            ::Eden::Performance::RecordGraphicsDrawDrop(
                ::Eden::Performance::GraphicsDrawDrop::NoPipeline);
            return;
        }
        // A newly selected pipeline may reserve more guest descriptors.
        // Keep any worker wait ahead of the paired cache mutexes.
        if (pipeline->HasDescriptorEntries() &&
            guest_descriptor_queue.PreflightExactGuestDraw(
                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation())) {
            gpu_memory->FlushCaching();
            pipeline = select_pipeline();
            if (!pipeline) {
                ::Eden::Performance::RecordGraphicsDrawDrop(
                    ::Eden::Performance::GraphicsDrawDrop::NoPipeline);
                return;
            }
        }
    }
#endif
#ifdef PS5_NATIVE
    // Pre-drain only when a new payload is GUARANTEED and the last ring
    // chunk is full. Reusable/uncertain payloads keep the original fallback.
    if (descriptor_buffer_ring.PreflightCapacity(
            scheduler, pipeline->DescriptorRingPreflightSize())) {
        gpu_memory->FlushCaching();
        pipeline = select_pipeline();
        if (!pipeline) {
            ::Eden::Performance::RecordGraphicsDrawDrop(
                ::Eden::Performance::GraphicsDrawDrop::NoPipeline);
            return;
        }
        // This GPU drain can change the selected pipeline after the earlier
        // descriptor preflight. Check its NEW reservation before taking the
        // buffer/texture mutex pair, so Acquire cannot wait under both locks.
        if (pipeline->HasDescriptorEntries() &&
            guest_descriptor_queue.PreflightExactGuestDraw(
                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation())) {
            gpu_memory->FlushCaching();
            pipeline = select_pipeline();
            if (!pipeline) {
                ::Eden::Performance::RecordGraphicsDrawDrop(
                    ::Eden::Performance::GraphicsDrawDrop::NoPipeline);
                return;
            }
        }
    }
#endif
#ifdef PS5_NATIVE
    draw_diag.stage = 1;
    draw_diag.pipeline_present = pipeline ? 1u : 0u;
#endif
    // Validate the actual selected stage, not the legacy primitive topology.
    // A workgroup count beyond the host limit cannot simply be split: each
    // vkCmdDrawMeshTasksEXT resets WorkGroupID, changing guest shader semantics.
    const auto validate_mesh_pipeline = [&] {
        mesh_draw = pipeline->IsMeshPipeline();
        if (!mesh_draw) return true;
        if (!mesh_group_count) {
            LOG_ERROR(Render_Vulkan, "Task/Mesh indirect draw unsupported");
        } else if (device.SupportsMeshDrawCount(pipeline->HasTaskStage(), *mesh_group_count)) {
            return true;
        } else {
            LOG_ERROR(Render_Vulkan, "Task/Mesh draw rejected: unsupported workgroup count {}",
                      *mesh_group_count);
        }
        ::Eden::Performance::RecordGraphicsDrawDrop(
            ::Eden::Performance::GraphicsDrawDrop::ConfigureRejected);
#ifdef PS5_NATIVE
        draw_diag.stage = 2;
#endif
        return false;
    };
    if (!validate_mesh_pipeline()) return;
#ifdef PS5_NATIVE
    // Only reserve thread-local storage here. Cache descriptors and shader
    // bindings are still read and validated under the paired cache locks.
    pipeline->PreflightDescriptorScratch();
#endif
    const bool cache_sample = ::Eden::Performance::ShouldSampleCacheDraw();
    const bool previous_sample = ::Eden::Performance::cache_draw_sample_active;
    ::Eden::Performance::cache_draw_sample_active = cache_sample;
    SCOPE_EXIT { ::Eden::Performance::cache_draw_sample_active = previous_sample; };
    ::Eden::Performance::CachePhaseTimer pair_wait{
        ::Eden::Performance::CachePhase::PairWait, cache_sample};
    std::scoped_lock lock{buffer_cache.mutex, texture_cache.mutex};
    pair_wait.Stop();
    ::Eden::Performance::CachePhaseTimer pair_held{
        ::Eden::Performance::CachePhase::PairHeld, cache_sample};
    // The guest framebuffer might have been remapped since its clear.
    // Confirm the exact original attachment with both cache locks held.
    if (native_samples != VK_SAMPLE_COUNT_1_BIT && native_msaa_clear) {
        auto& candidate = *native_msaa_clear;
        texture_cache.UpdateRenderTargets(false);
        const Framebuffer* const current = texture_cache.GetFramebuffer();
        const bool same_guest_attachment =
            current && current->Handle() == candidate.original_guest_framebuffer &&
            current->Samples() == VK_SAMPLE_COUNT_1_BIT &&
            current->NumImages() == 1 && current->NumColorBuffers() == 1 &&
            current->ColorAttachmentImage(0) == candidate.target.guest_image &&
            current->ColorAttachmentView(0) == candidate.target.guest_view &&
            current->RenderArea().width == candidate.target.extent.width &&
            current->RenderArea().height == candidate.target.extent.height;
        if (!same_guest_attachment ||
            (!candidate.started &&
             (!candidate.prepared || !native_msaa_shadow ||
              !native_msaa_shadow->BeginPrepared(
                  *candidate.prepared, candidate.target,
                  pipeline->NativeRenderPass(), native_samples, false)))) {
            native_msaa_clear.reset();
            native_samples = VK_SAMPLE_COUNT_1_BIT;
            pipeline = pipeline_cache.CurrentGraphicsPipeline();
            if (!pipeline) {
                ::Eden::Performance::RecordGraphicsDrawDrop(
                    ::Eden::Performance::GraphicsDrawDrop::NoPipeline);
                return;
            }
        } else if (!candidate.started) {
            candidate.started = true;
        }
    }
    // Shadow validation may have reselected a pipeline under the cache locks.
    if (!validate_mesh_pipeline()) return;
    prepared_pipeline = pipeline;
    probe_pipeline = pipeline;
    SCOPE_EXIT {
        prepared_pipeline = nullptr;
    };
    // update engine as channel may be different.
    ::Eden::Performance::CachePhaseTimer configure_phase{
        ::Eden::Performance::CachePhase::PipelineConfigure, cache_sample};
    pipeline->SetEngine(maxwell3d, gpu_memory);
    // Mesh draw workgroups are not indexed vertices. Only standard vertex
    // draw calls may be split into handle-homogeneous runs.
    const auto prepare_attribute_handles = [&] {
        attribute_handle_pipeline = nullptr;
        attribute_handle_source.reset();
        attribute_handle_runs.clear();
        if (split_attribute_handles && !pipeline->IsMeshPipeline() && pipeline->UsesAttributeHandle()) {
            attribute_handle_source = pipeline->AttributeHandleSource();
            CollectAttributeHandleRuns(is_indexed);
            if (!attribute_handle_runs.empty()) {
                attribute_handle_pipeline = pipeline;
                pipeline->SetAttributeHandle(attribute_handle_runs.front().handle);
            }
        }
    };
    prepare_attribute_handles();
#ifdef PS5_NATIVE
    draw_diag.stage = 3;
#endif
    bool pipeline_ok = pipeline->Configure(is_indexed);
    if (!pipeline_ok && pipeline->UsesForcedMsaaShadow()) {
        // The shader may read/store its destination or the texture cache
        // may have ended the shadow pass while binding descriptors.
        // Resolve and RETRY this draw via the unchanged guest 1x pipeline.
        if (native_msaa_shadow) (void)native_msaa_shadow->EndPrepared();
        native_msaa_clear.reset();
        native_samples = VK_SAMPLE_COUNT_1_BIT;
        pipeline = pipeline_cache.CurrentGraphicsPipeline();
        if (pipeline && !validate_mesh_pipeline()) return;
        if (pipeline) {
            prepared_pipeline = pipeline;
            probe_pipeline = pipeline;
            pipeline->SetEngine(maxwell3d, gpu_memory);
            // The 1x pipeline owns its own descriptor/attribute state. The
            // rejected shadow is not a valid owner for later split draws.
            prepare_attribute_handles();
            pipeline_ok = pipeline->Configure(is_indexed);
        }
    }
    configure_phase.Stop();
    if (!pipeline_ok) {
        ::Eden::Performance::RecordGraphicsDrawDrop(
            ::Eden::Performance::GraphicsDrawDrop::ConfigureRejected);
        return;
    }

    ::Eden::Performance::CachePhaseTimer dynamic_phase{
        ::Eden::Performance::CachePhase::DynamicStates, cache_sample};
    UpdateDynamicStates(pipeline);
    dynamic_phase.Stop();

    ::Eden::Performance::CachePhaseTimer draw_phase{
        ::Eden::Performance::CachePhase::QueryAndDraw, cache_sample};
    query_cache.NotifySegment(true);
    HandleTransformFeedback();
    query_cache.CounterEnable(VideoCommon::QueryType::ZPassPixelCount64, maxwell3d->regs.zpass_pixel_count_enable);
#ifdef PS5_NATIVE
    draw_diag.dispatched = true;
    {
        static std::atomic<u32> draw_ok_trace{};
        char line[192];
        std::snprintf(line, sizeof(line),
            "EDEN_R08_DRAW_OK indexed=%u mesh=%u mesh_count=%u",
            is_indexed ? 1u : 0u, mesh_draw ? 1u : 0u,
            mesh_group_count ? static_cast<unsigned>(*mesh_group_count) : 0u);
        R08DrawDiag(draw_ok_trace, line);
    }
#endif
    draw_func();
    draw_phase.Stop();
}

void RasterizerVulkan::CollectAttributeHandleRuns(bool is_indexed) {
    using VertexAttribute = Maxwell::VertexAttribute;
    const auto& regs = maxwell3d->regs;
    const auto& state = maxwell3d->draw_manager.draw_state;
    const u32 total = is_indexed ? state.index_buffer.count : state.vertex_buffer.count;
    if (total == 0) return;

    const VertexAttribute* source{};
    u32 component_byte_offset{};
    if (attribute_handle_source) {
        // Generic0X..Generic31W are four consecutive IR values per input.
        // Only 32-bit components can be read as an unmodified texture handle.
        constexpr u32 first = static_cast<u32>(Shader::IR::Attribute::Generic0X);
        constexpr u32 last = static_cast<u32>(Shader::IR::Attribute::Generic31W);
        const u32 encoded = *attribute_handle_source;
        if (encoded >= first && encoded <= last) {
            const u32 generic = (encoded - first) / 4;
            const u32 component = (encoded - first) % 4;
            if (generic < regs.vertex_attrib_format.size()) {
                const auto& attr = regs.vertex_attrib_format[generic];
                const bool is_32bit =
                    attr.size == VertexAttribute::Size::Size_R32 ||
                    attr.size == VertexAttribute::Size::Size_R32_G32 ||
                    attr.size == VertexAttribute::Size::Size_R32_G32_B32 ||
                    attr.size == VertexAttribute::Size::Size_R32_G32_B32_A32;
                if (!attr.constant && is_32bit && component < attr.ComponentCount() &&
                    (attr.type == VertexAttribute::Type::UInt ||
                     attr.type == VertexAttribute::Type::SInt ||
                     attr.type == VertexAttribute::Type::Float)) {
                    source = &attr;
                    component_byte_offset = component * sizeof(u32);
                }
            }
        }
    }
    if (!source && !attribute_handle_source) {
        // Only legacy shaders without an explicit source may use the old lookup
        // until the shader is recompiled. Never guess a component on an
        // unsupported packed or normalized attribute format.
        for (const auto& attr : regs.vertex_attrib_format) {
            if (attr.constant || attr.size == VertexAttribute::Size::Invalid) continue;
            if (attr.type == VertexAttribute::Type::UInt ||
                attr.type == VertexAttribute::Type::SInt) {
                source = &attr;
                break;
            }
        }
    }
    if (!source) {
        attribute_handle_runs.push_back({0, total, 0});
        return;
    }
    const auto& stream = regs.vertex_streams[source->buffer.Value()];
    if (!stream.IsEnabled()) {
        attribute_handle_runs.push_back({0, total, 0});
        return;
    }

    const u32 primitive_size =
        state.topology == Maxwell::PrimitiveTopology::Triangles ? 3 : total;
    const GPUVAddr base_address = stream.Address() + source->offset +
                                 component_byte_offset;
#ifdef PS5_NATIVE
    // FC27 uses a vertex-attribute texture handle on indexed triangle draws.
    // OnCPUWrite is serialized by buffer_cache.mutex before guest memcpy, so
    // this scan must stay under that lock. Reduce only repeated GMMU walks:
    // prefetch a small, fully-mapped index span and decode sampled indices
    // from it. Authenticated NS2 channels retain the original per-index path.
    struct AttributeIndexBatch {
        std::array<u8, 256> bytes{};
        u32 first_position{};
        u32 position_count{};
        size_t index_width{};
        bool valid{};
    } index_batch;
#endif
    const auto read_index = [&](u32 position) {
        const auto& indices = state.index_buffer;
        const size_t index_width = indices.FormatSizeInBytes();
        if (index_width == 0 || index_width > sizeof(u32)) return u32{};
#ifdef PS5_NATIVE
        if (!gpu_memory->UsesNativeTiling()) {
            if (index_batch.valid && index_batch.index_width == index_width &&
                position >= index_batch.first_position &&
                position - index_batch.first_position < index_batch.position_count) {
                u32 index{};
                const size_t byte_offset =
                    static_cast<size_t>(position - index_batch.first_position) * index_width;
                std::memcpy(&index, index_batch.bytes.data() + byte_offset, index_width);
                return index;
            }
            if (position < total) {
                const size_t max_positions = index_batch.bytes.size() / index_width;
                const u32 position_count =
                    (std::min)(total - position, static_cast<u32>(max_positions));
                const GPUVAddr offset = static_cast<GPUVAddr>(position) * index_width;
                const GPUVAddr start = indices.IndexStart();
                const GPUVAddr address = start + offset;
                const size_t read_bytes = static_cast<size_t>(position_count) * index_width;
                const bool address_ok =
                    (position == 0 || offset / index_width == position) &&
                    address >= start && read_bytes != 0 &&
                    address <= ~GPUVAddr{0} - static_cast<GPUVAddr>(read_bytes);
                if (position_count > 1 && address_ok &&
                    gpu_memory->IsFullyMappedRange(address, read_bytes)) {
                    gpu_memory->ReadBlockUnsafe(address, index_batch.bytes.data(), read_bytes);
                    index_batch.first_position = position;
                    index_batch.position_count = position_count;
                    index_batch.index_width = index_width;
                    index_batch.valid = true;
                    u32 index{};
                    std::memcpy(&index, index_batch.bytes.data(), index_width);
                    return index;
                }
            }
        }
#endif
        const GPUVAddr address = indices.IndexStart() +
                                 static_cast<GPUVAddr>(position) * index_width;
        u32 index{};
        gpu_memory->ReadBlockUnsafe(address, &index, index_width);
        return index;
    };
    const auto read_handle = [&](u32 position) {
        const u32 vertex =
            is_indexed ? static_cast<u32>(state.base_index + read_index(position))
                       : state.vertex_buffer.first + position;
        return gpu_memory->Read<u32>(base_address +
                                     static_cast<GPUVAddr>(vertex) * stream.stride);
    };
    // Prevent a malicious/invalid guest draw from allocating one GPU command
    // per primitive without bound. The original non-split path is preserved.
    constexpr u32 max_runs = 4096;
    for (u32 first = 0; first + primitive_size <= total &&
                       attribute_handle_runs.size() < max_runs;
         first += primitive_size) {
        const u32 handle = read_handle(first);
        if (!attribute_handle_runs.empty() &&
            attribute_handle_runs.back().handle == handle) {
            attribute_handle_runs.back().count += primitive_size;
        } else {
            attribute_handle_runs.push_back({first, primitive_size, handle});
        }
    }
    if (attribute_handle_runs.empty()) {
        attribute_handle_runs.push_back({0, total, read_handle(0)});
    } else {
        const u32 covered = attribute_handle_runs.back().first +
                            attribute_handle_runs.back().count;
        if (covered < total) {
            // No partial draw is allowed. Fallback conservatively to the
            // first handle if the guest exceeds the run budget.
            attribute_handle_runs.clear();
            attribute_handle_runs.push_back({0, total, read_handle(0)});
        }
    }
}

void RasterizerVulkan::Draw(bool is_indexed, u32 instance_count) {
#ifdef PS5_NATIVE
    // Bananza's reset draw only zeros the terrain indirect records. The host
    // performs those stores coherently; skip the point draw as Eglantine does.
    const auto try_reset_indirect = [this, is_indexed, instance_count]() -> bool {
        const auto& regs = maxwell3d->regs;
        const auto& draw = maxwell3d->draw_manager.draw_state;
        // Only the non-indexed, single-instance point draw can execute the reset
        // kernel. Skip every other draw before touching guest memory.
        if (is_indexed || instance_count != 1 ||
            (regs.reg_array[0x114c / 4] & 1U) != 0 ||
            draw.topology != Tegra::Engines::Maxwell3D::Regs::PrimitiveTopology::Points) {
            return false;
        }
        const auto& program = regs.pipelines[1];
        const GPUVAddr program_address = Shader::Ampere::NativeGraphicsProgramAddress(
            program.reserved[0], program.reserved[1]);
        if (!program_address) {
            return false;
        }
        auto& registry = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
        if (!registry.CaptureGraphicsTicket(maxwell3d)) {
            return false;
        }
        const GPUVAddr code_address = program_address + 0x80;
        std::array<u32, VideoCommon::NativeIndirectReset::Program.size()> code{};
        if (!Shader::Ampere::NativeGpuRange49(code_address, sizeof(code)) ||
            !gpu_memory->IsFullyMappedRange(code_address, sizeof(code))) {
            return false;
        }
        gpu_memory->ReadBlock(code_address, code.data(), sizeof(code));
        if (!VideoCommon::NativeIndirectReset::Matches(code)) {
            return false;
        }
        const auto reject = [](std::string_view reason) {
            static u32 reported{};
            if (reported++ < 8) {
                LOG_WARNING(HW_GPU, "EDEN_NS2_INDIRECT_RESET rejected: {}", reason);
            }
            return false;
        };
        FlushWork();
        gpu_memory->FlushCaching();
        const auto in_gpu_range = [this](u64 address, size_t size) {
            return size != 0 && address <= (std::numeric_limits<u64>::max)() - size &&
                   gpu_memory->IsWithinGPUAddressRange(address) &&
                   gpu_memory->IsWithinGPUAddressRange(address + size - 1);
        };
        const auto& cbufs = maxwell3d->state.shader_stages[0].const_buffers;
        if (cbufs.empty()) {
            return reject("vertex CBUF missing");
        }
        const auto& cbuf = cbufs[0];
        if (cbuf.size < 0x120 ||
            !VideoCommon::NativeGraphicsCbufWordAdmissible(cbuf.enabled, cbuf.address,
                                                           cbuf.size, 0x110) ||
            !VideoCommon::NativeGraphicsCbufWordAdmissible(cbuf.enabled, cbuf.address,
                                                           cbuf.size, 0x114) ||
            !Shader::Ampere::NativeGpuRange49(cbuf.address + 0x110, 16) ||
            !gpu_memory->IsFullyMappedRange(cbuf.address + 0x110, 16)) {
            return reject("descriptor unavailable");
        }
        std::array<u64, 2> descriptor{};
        gpu_memory->ReadBlock(cbuf.address + 0x110, descriptor.data(), sizeof(descriptor));
        const u64 list = descriptor[0];
        if (descriptor[1] > std::numeric_limits<u32>::max()) {
            return reject("list size out of range");
        }
        const u32 first = draw.vertex_buffer.first;
        const u32 count = draw.vertex_buffer.count;
        const auto range = VideoCommon::NativeIndirectReset::GetListRange(
            list, static_cast<u32>(descriptor[1]), first, count);
        if (!range || !in_gpu_range(range->address, range->bytes) ||
            !gpu_memory->IsFullyMappedRange(range->address, range->bytes)) {
            return reject("list outside mapped descriptor");
        }
        std::vector<u64> pointers(static_cast<size_t>(count));
        gpu_memory->ReadBlock(range->address, pointers.data(), range->bytes);
        for (const u64 pointer : pointers) {
            if (!pointer || (pointer & 3U) != 0) {
                return reject("record is null or unaligned");
            }
            if (!in_gpu_range(pointer, sizeof(VideoCommon::NativeIndirectReset::Record)) ||
                !gpu_memory->IsFullyMappedRange(pointer,
                                                sizeof(VideoCommon::NativeIndirectReset::Record))) {
                return reject("record not mapped");
            }
            if (pointer < range->address + range->bytes &&
                range->address < pointer + sizeof(VideoCommon::NativeIndirectReset::Record)) {
                return reject("record overlaps pointer list");
            }
            const auto segments = gpu_memory->GetSubmappedRange(
                pointer, sizeof(VideoCommon::NativeIndirectReset::Record));
            if (segments.size() != 1 || segments[0].first != pointer ||
                segments[0].second != sizeof(VideoCommon::NativeIndirectReset::Record)) {
                return reject("record crosses a mapping boundary");
            }
        }
        const std::span<const u8> record{
            reinterpret_cast<const u8*>(VideoCommon::NativeIndirectReset::Record.data()),
            sizeof(VideoCommon::NativeIndirectReset::Record)};
        for (const u64 pointer : pointers) {
            AccelerateInlineToMemory(pointer, record.size(), record);
        }
        static u32 reported{};
        if (reported++ < 5) {
            LOG_INFO(HW_GPU, "EDEN_NS2_INDIRECT_RESET draws={} records={}", reported, count);
        }
        return true;
    };
    if (try_reset_indirect()) {
        return;
    }
#endif
    split_attribute_handles = true;
    SCOPE_EXIT {
        split_attribute_handles = false;
        attribute_handle_pipeline = nullptr;
        attribute_handle_source.reset();
        attribute_handle_runs.clear();
    };
    const auto& state = maxwell3d->draw_manager.draw_state;
    const u32 mesh_group_count = is_indexed ? state.index_buffer.count : state.vertex_buffer.count;
    PrepareDraw(is_indexed, mesh_group_count, [this, is_indexed, instance_count, mesh_group_count] {
        const auto& draw_state = maxwell3d->draw_manager.draw_state;
        const u32 num_instances{instance_count};
        // Quads/QuadStrip expansion applies to legacy vertices, never to
        // Task/Mesh workgroups. Preserve the exact guest count in the FIFO.
        const DrawParams draw_params = prepared_pipeline->IsMeshPipeline()
            ? DrawParams{0, 1, 0, mesh_group_count, 0, false}
            : MakeDrawParams(draw_state, num_instances, is_indexed);

        const auto record_draw = [this, pipeline = prepared_pipeline](DrawParams params) {
            scheduler.Record([params, pipeline](vk::CommandBuffer cmdbuf) {
                if (!pipeline || !pipeline->CanExecuteRecordedDraw()) {
                    ::Eden::Performance::RecordGraphicsDrawDrop(
                        ::Eden::Performance::GraphicsDrawDrop::WorkerPipelineFailed);
                    return;
                }
                if (pipeline->IsMeshPipeline()) {
                    cmdbuf.DrawMeshTasksEXT(params.num_vertices, 1, 1);
                    return;
                }
                if (params.is_indexed) {
                    cmdbuf.DrawIndexed(params.num_vertices, params.num_instances,
                                       params.first_index, params.base_vertex,
                                       params.base_instance);
                } else {
                    cmdbuf.Draw(params.num_vertices, params.num_instances,
                                params.base_vertex, params.base_instance);
                }
            });
        };
        if (attribute_handle_pipeline && attribute_handle_runs.size() > 1) {
            for (size_t i = 0; i < attribute_handle_runs.size(); ++i) {
                const auto& run = attribute_handle_runs[i];
                if (i != 0) {
                    attribute_handle_pipeline->SetAttributeHandle(run.handle);
                    if (!attribute_handle_pipeline->Configure(is_indexed)) continue;
                }
                DrawParams params = draw_params;
                params.num_vertices = run.count;
                if (is_indexed) params.first_index += run.first;
                else params.base_vertex += run.first;
                record_draw(params);
            }
        } else {
            record_draw(draw_params);
        }

        // Log draw call
        if (GPU::Logging::IsActive() &&
            Settings::values.gpu_log_vulkan_calls.GetValue()) {
            const std::string params = is_indexed ?
                fmt::format("vertices={}, instances={}, firstIndex={}, baseVertex={}, baseInstance={}",
                    draw_params.num_vertices, draw_params.num_instances,
                    draw_params.first_index, draw_params.base_vertex, draw_params.base_instance) :
                fmt::format("vertices={}, instances={}, firstVertex={}, firstInstance={}",
                    draw_params.num_vertices, draw_params.num_instances,
                    draw_params.base_vertex, draw_params.base_instance);
            GPU::Logging::GPULogger::GetInstance().LogVulkanCall(
                is_indexed ? "vkCmdDrawIndexed" : "vkCmdDraw", params, VK_SUCCESS);
        }
    });
    SyncProbe(scheduler, "draw", probe_pipeline);
}

void RasterizerVulkan::DrawIndirect() {
    // Indirect quads need per-command topology expansion, not a direct LUT.
    // Never submit an unconverted guest command against a triangle pipeline.
    const auto topology = maxwell3d->draw_manager.draw_state.topology;
    if (topology == Maxwell::PrimitiveTopology::Quads ||
        topology == Maxwell::PrimitiveTopology::QuadStrip) {
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> indirect_topology_drop{};
            char diag[192];
            std::snprintf(diag, sizeof(diag),
                "EDEN_R08_INDIRECT_DROP reason=topology topology=%u",
                static_cast<unsigned>(topology));
            R08DrawDiag(indirect_topology_drop, diag);
        }
#endif
        return;
    }
    const auto& params = maxwell3d->draw_manager.indirect_state;
#ifdef PS5_NATIVE
    {
        static std::atomic<u32> indirect_trace{};
        char diag[256];
        std::snprintf(diag, sizeof(diag),
            "EDEN_R08_INDIRECT_ENTER indexed=%u count=%u byte_count=%u stride=%llu max=%llu",
            params.is_indexed ? 1u : 0u, params.include_count ? 1u : 0u,
            params.is_byte_count ? 1u : 0u,
            static_cast<unsigned long long>(params.stride),
            static_cast<unsigned long long>(params.max_draw_counts));
        R08DrawDiag(indirect_trace, diag);
    }
#endif
    // Reject invalid driver-owned indirect arguments before any guest cache
    // acquisition or GPU submission. Preserve OpenGL's separate contract.
    // Unlike vkCmdDrawIndirect with drawCount <= 1, the Count variants
    // always require a complete, aligned command stride (Vulkan 03110/03142).
    // Do not change the separate OpenGL convention for a zero stride.
    const size_t count_stride_min = params.is_indexed ?
        sizeof(VkDrawIndexedIndirectCommand) : sizeof(VkDrawIndirectCommand);
    if ((params.include_count && !device.CanDrawIndirectCount()) ||
        (!params.is_byte_count && !params.include_count &&
         !device.CanDrawIndirectMulti(params.max_draw_counts)) ||
        (params.is_byte_count && !device.CanDrawIndirectByteCount(params.stride)) ||
        (params.include_count &&
         (params.stride < count_stride_min || (params.stride % sizeof(u32)) != 0)) ||
        (!params.is_byte_count &&
         params.max_draw_counts > device.GetPhysical().GetProperties().limits.maxDrawIndirectCount)) {
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> indirect_args_drop{};
            char diag[256];
            std::snprintf(diag, sizeof(diag),
                "EDEN_R08_INDIRECT_DROP reason=args indexed=%u count=%u byte_count=%u stride=%llu max=%llu",
                params.is_indexed ? 1u : 0u, params.include_count ? 1u : 0u,
                params.is_byte_count ? 1u : 0u,
                static_cast<unsigned long long>(params.stride),
                static_cast<unsigned long long>(params.max_draw_counts));
            R08DrawDiag(indirect_args_drop, diag);
        }
#endif
        return;
    }
    buffer_cache.SetDrawIndirect(&params);
    PrepareDraw(params.is_indexed, std::nullopt, [this, &params] {
        // A native mesh indirect command has a different buffer ABI.
        // Reject it explicitly; invoking legacy DrawIndirect would use the
        // wrong command format and could corrupt the render stream.
        if (mesh_draw) {
            ::Eden::Performance::RecordGraphicsDrawDrop(
                ::Eden::Performance::GraphicsDrawDrop::ConfigureRejected);
            LOG_ERROR(Render_Vulkan, "Task/Mesh indirect draw unsupported");
            return;
        }
        // Fragmented guest command pages are gathered using GPU-owned buffers;
        // no CPU snapshot may override newer commands produced by the GPU.
        const auto [buffer_obj, offset] = buffer_cache.GetDrawIndirectGpuBuffer();
        if (buffer_obj == VK_NULL_HANDLE) {
#ifdef PS5_NATIVE
            {
                static std::atomic<u32> indirect_null_buffer{};
                char diag[192];
                std::snprintf(diag, sizeof(diag),
                    "EDEN_R08_INDIRECT_DROP reason=null_buffer indexed=%u offset=%llu",
                    params.is_indexed ? 1u : 0u,
                    static_cast<unsigned long long>(offset));
                R08DrawDiag(indirect_null_buffer, diag);
            }
#endif
            return;
        }
        if (params.is_byte_count) {
            scheduler.Record([buffer_obj, offset,
                              stride = params.stride,
                              pipeline = prepared_pipeline](vk::CommandBuffer cmdbuf) {
                if (!pipeline || !pipeline->CanExecuteRecordedDraw()) {
                    ::Eden::Performance::RecordGraphicsDrawDrop(
                        ::Eden::Performance::GraphicsDrawDrop::WorkerPipelineFailed);
                    return;
                }
                cmdbuf.DrawIndirectByteCountEXT(1, 0, buffer_obj, offset, 0,
                                                static_cast<u32>(stride));
            });
            return;
        }
        if (params.include_count) {
            const auto count = buffer_cache.GetDrawIndirectCount();
            const auto& draw_buffer = count.first;
            const auto& offset_base = count.second;
            if (!draw_buffer) {
#ifdef PS5_NATIVE
                {
                    static std::atomic<u32> indirect_null_count_buffer{};
                    char diag[192];
                    std::snprintf(diag, sizeof(diag),
                        "EDEN_R08_INDIRECT_DROP reason=null_count_buffer indexed=%u offset_base=%llu",
                        params.is_indexed ? 1u : 0u,
                        static_cast<unsigned long long>(offset_base));
                    R08DrawDiag(indirect_null_count_buffer, diag);
                }
#endif
                return;
            }
            scheduler.Record([draw_buffer_obj = draw_buffer->Handle(),
                              buffer_obj, offset_base, offset,
                              params, pipeline = prepared_pipeline](vk::CommandBuffer cmdbuf) {
                if (!pipeline || !pipeline->CanExecuteRecordedDraw()) {
                    ::Eden::Performance::RecordGraphicsDrawDrop(
                        ::Eden::Performance::GraphicsDrawDrop::WorkerPipelineFailed);
                    return;
                }
                if (params.is_indexed) {
                    cmdbuf.DrawIndexedIndirectCount(
                        buffer_obj, offset, draw_buffer_obj, offset_base,
                        static_cast<u32>(params.max_draw_counts), static_cast<u32>(params.stride));
                } else {
                    cmdbuf.DrawIndirectCount(buffer_obj, offset, draw_buffer_obj, offset_base,
                                             static_cast<u32>(params.max_draw_counts),
                                             static_cast<u32>(params.stride));
                }
            });
            return;
        }
        scheduler.Record([buffer_obj, offset, params,
                          pipeline = prepared_pipeline](vk::CommandBuffer cmdbuf) {
            if (!pipeline || !pipeline->CanExecuteRecordedDraw()) {
                ::Eden::Performance::RecordGraphicsDrawDrop(
                    ::Eden::Performance::GraphicsDrawDrop::WorkerPipelineFailed);
                return;
            }
            if (params.is_indexed) {
                cmdbuf.DrawIndexedIndirect(buffer_obj, offset,
                                           static_cast<u32>(params.max_draw_counts),
                                           static_cast<u32>(params.stride));
            } else {
                cmdbuf.DrawIndirect(buffer_obj, offset, static_cast<u32>(params.max_draw_counts),
                                    static_cast<u32>(params.stride));
            }
        });

        // Log indirect draw call
        if (GPU::Logging::IsActive() &&
            Settings::values.gpu_log_vulkan_calls.GetValue()) {
            const std::string log_params = fmt::format("drawCount={}, stride={}",
                params.max_draw_counts, params.stride);
            GPU::Logging::GPULogger::GetInstance().LogVulkanCall(
                params.is_indexed ? "vkCmdDrawIndexedIndirect" : "vkCmdDrawIndirect",
                log_params, VK_SUCCESS);
        }
    });
    buffer_cache.SetDrawIndirect(nullptr);
}

void RasterizerVulkan::DrawTexture() {
    SCOPE_EXIT { SyncProbe(scheduler, "draw_texture", nullptr); };

    SCOPE_EXIT {
        gpu.TickWork();
    };
    FlushWork();
    // Apply queued guest page remaps before reading cache-owned texture views.
    // InnerInvalidation itself locks texture_cache.mutex.
    gpu_memory->FlushCaching();

    std::scoped_lock l{texture_cache.mutex};
    texture_cache.SynchronizeDescriptors(false);
    texture_cache.UpdateRenderTargets(false);

#ifdef PS5_NATIVE
    // Raw blit uses its own viewport/scissor and pipeline. The next
    // guest draw restores dynamic state after Scheduler::InvalidateState.
    // Avoid wasted state setup while texture_cache.mutex is held.
#else
    UpdateDynamicStates();
#endif

    query_cache.NotifySegment(true);
    query_cache.CounterEnable(VideoCommon::QueryType::ZPassPixelCount64, maxwell3d->regs.zpass_pixel_count_enable);
    const auto& draw_texture_state = maxwell3d->draw_manager.draw_texture_state;
    const auto& sampler = texture_cache.GetSampler(draw_texture_state.src_sampler, false);
    const auto& texture = texture_cache.GetImageView(draw_texture_state.src_texture);
    const auto* framebuffer = texture_cache.GetFramebuffer();

    const bool src_rescaling = texture_cache.IsRescaling() && texture.IsRescaled();
    const bool dst_rescaling = texture_cache.IsRescaling() && framebuffer->IsRescaled();

    const auto ScaleSrc = [&](auto dim_f) -> s32 {
        auto dim = static_cast<s32>(dim_f);
        return src_rescaling ? Settings::values.resolution_info.ScaleUp(dim) : dim;
    };

    const auto ScaleDst = [&](auto dim_f) -> s32 {
        auto dim = static_cast<s32>(dim_f);
        return dst_rescaling ? Settings::values.resolution_info.ScaleUp(dim) : dim;
    };

    Region2D dst_region = {Offset2D{.x = ScaleDst(draw_texture_state.dst_x0),
                                    .y = ScaleDst(draw_texture_state.dst_y0)},
                           Offset2D{.x = ScaleDst(draw_texture_state.dst_x1),
                                    .y = ScaleDst(draw_texture_state.dst_y1)}};
    Region2D src_region = {Offset2D{.x = ScaleSrc(draw_texture_state.src_x0),
                                    .y = ScaleSrc(draw_texture_state.src_y0)},
                           Offset2D{.x = ScaleSrc(draw_texture_state.src_x1),
                                    .y = ScaleSrc(draw_texture_state.src_y1)}};
    Extent3D src_size = {static_cast<u32>(ScaleSrc(texture.size.width)),
                         static_cast<u32>(ScaleSrc(texture.size.height)), texture.size.depth};

    // Eglantine 15757b62 / Bananza: a buffer texture or an image whose
    // backing allocation is not resident has no sampleable render target.
    // Drawing it would later enqueue a Vulkan barrier/descriptor using a
    // null image on RADV; the guest operation has no source pixels to copy.
    if (texture.RenderTarget() == VK_NULL_HANDLE) {
        return;
    }

    std::optional<VkRect2D> scissor;
    if (maxwell3d->regs.scissor_test[0].enable) {
        u32 up_scale = 1;
        u32 down_shift = 0;
        if (dst_rescaling) {
            up_scale = Settings::values.resolution_info.up_scale;
            down_shift = Settings::values.resolution_info.down_shift;
        }
        scissor = GetScissorState(maxwell3d->regs, 0, up_scale, down_shift);
    }

    const auto& fb_images = framebuffer->Images();
    const auto fb_end = fb_images.begin() + framebuffer->NumImages();
    const bool src_is_target =
        std::find(fb_images.begin(), fb_end, texture.ImageHandle()) != fb_end;
    if (src_is_target && src_rescaling == dst_rescaling &&
        src_region.start.x == dst_region.start.x && src_region.start.y == dst_region.start.y &&
        src_region.end.x == dst_region.end.x && src_region.end.y == dst_region.end.y &&
        maxwell3d->regs.blend.enable[0] == 0) {
        return;
    }

    blit_image.BlitColor(framebuffer, texture.RenderTarget(), texture.ImageHandle(),
                         sampler->Handle(), dst_region, src_region, src_size, scissor);
}

void RasterizerVulkan::Clear(u32 layer_count) {
    SCOPE_EXIT { SyncProbe(scheduler, "clear", nullptr); };
    FlushWork();
#ifndef PS5_NATIVE
    gpu_memory->FlushCaching();
#endif

    // A new guest clear invalidates the previous frame's shadow candidate,
    // even if this clear proves ineligible. An already-active shadow will
    // resolve on the ordinary guest renderpass transition below.
    native_msaa_clear.reset();
    auto& regs = maxwell3d->regs;
    const bool use_color = regs.clear_surface.R || regs.clear_surface.G || regs.clear_surface.B ||
                           regs.clear_surface.A;
    const bool use_depth = regs.clear_surface.Z;
    const bool use_stencil = regs.clear_surface.S;
    if (!use_color && !use_depth && !use_stencil) {
        return;
    }
#ifdef PS5_NATIVE
    // An all-masked clear is not a GPU write. Preserve FlushWork and the
    // debug probe but do not pay for guest remap/invalidation processing here;
    // the next real rendering operation drains it before reading textures.
    gpu_memory->FlushCaching();
#endif
    std::scoped_lock lock{texture_cache.mutex};
    texture_cache.UpdateRenderTargets(true, layer_count);
    const Framebuffer* const framebuffer = texture_cache.GetFramebuffer();
    if (framebuffer->LeavesOutDepth() && (use_depth || use_stencil)) {
        // The depth buffer has another sample count than the color targets, so no render pass
        // holds both: clear it in one of its own.
        if (use_color) {
            ClearFramebuffer(regs, layer_count, framebuffer, true, false, false);
        }
        ClearFramebuffer(regs, layer_count, texture_cache.GetFramebuffer(0), false, use_depth,
                         use_stencil);
        return;
    }
    ClearFramebuffer(regs, layer_count, framebuffer, use_color, use_depth, use_stencil);
}

void RasterizerVulkan::ClearFramebuffer(Tegra::Engines::Maxwell3D::Regs& regs, u32 layer_count,
                                        const Framebuffer* framebuffer, bool use_color,
                                        bool use_depth, bool use_stencil) {
    const VkExtent2D render_area = framebuffer->RenderArea();
    const u32 framebuffer_layers = framebuffer->Layers();
    const u32 clear_base_layer = regs.clear_surface.layer;
    if (layer_count == 0 || clear_base_layer >= framebuffer_layers) {
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> range_drop{};
            char diag[224];
            std::snprintf(diag, sizeof(diag),
                "EDEN_R08_CLEAR_SKIP reason=range use=%u/%u/%u layer_count=%u base=%u fb_layers=%u %ux%u",
                use_color ? 1u : 0u, use_depth ? 1u : 0u, use_stencil ? 1u : 0u,
                static_cast<unsigned>(layer_count), static_cast<unsigned>(clear_base_layer),
                static_cast<unsigned>(framebuffer_layers),
                static_cast<unsigned>(render_area.width),
                static_cast<unsigned>(render_area.height));
            R08DrawDiag(range_drop, diag);
        }
#endif
        return;
    }
    const u32 clear_layer_count =
        (std::min)(layer_count, framebuffer_layers - clear_base_layer);
    const bool clear_covers_all_layers =
        clear_base_layer == 0 && clear_layer_count == framebuffer_layers;

    constexpr bool ENABLE_DEFERRED_CLEAR = true;
    const bool color_full_channels = regs.clear_surface.R && regs.clear_surface.G &&
                                     regs.clear_surface.B && regs.clear_surface.A;
    const bool stencil_partial = use_stencil && framebuffer->HasAspectStencilBit() &&
                                 regs.stencil_front_mask != 0xFF && regs.stencil_front_mask != 0;
    const bool ds_used = use_depth || use_stencil;
    const bool ds_deferrable =
        !ds_used || ((!framebuffer->HasAspectDepthBit() || use_depth) &&
                     (!framebuffer->HasAspectStencilBit() || use_stencil) && !stencil_partial);
    u32 up_scale = 1;
    u32 down_shift = 0;
    if (texture_cache.IsRescaling()) {
        up_scale = Settings::values.resolution_info.up_scale;
        down_shift = Settings::values.resolution_info.down_shift;
    }
    VkRect2D default_scissor{};
    default_scissor.offset.x = 0;
    default_scissor.offset.y = 0;
    default_scissor.extent.width = (std::numeric_limits<s32>::max)();
    default_scissor.extent.height = (std::numeric_limits<s32>::max)();

    VkClearRect clear_rect{
        .rect = regs.clear_control.use_scissor ? GetScissorState(regs, 0, up_scale, down_shift)
                                               : default_scissor,
        .baseArrayLayer = clear_base_layer,
        .layerCount = clear_layer_count,
    };
    const auto clamp_rect_to_render_area = [render_area](VkRect2D& rect) -> bool {
        const auto clamp_axis = [](s32& offset, u32& extent, u32 limit) {
            auto clamp_offset = [&offset, limit]() {
                if (limit == 0) {
                    offset = 0;
                    return;
                }
                offset = std::clamp(offset, 0, static_cast<s32>(limit));
            };

            if (extent == 0) {
                clamp_offset();
                return;
            }
            if (offset < 0) {
                const u32 shrink = (std::min)(extent, static_cast<u32>(-static_cast<s64>(offset)));
                extent -= shrink;
                offset = 0;
            }
            if (limit == 0) {
                extent = 0;
                offset = 0;
                return;
            }
            if (offset >= s32(limit)) {
                offset = s32(limit);
                extent = 0;
                return;
            }
            const u64 end_coord = u64(offset) + extent;
            if (end_coord > limit) {
                extent = limit - u32(offset);
            }
        };

        clamp_axis(rect.offset.x, rect.extent.width, render_area.width);
        clamp_axis(rect.offset.y, rect.extent.height, render_area.height);
        return rect.extent.width != 0 && rect.extent.height != 0;
    };
    if (!clamp_rect_to_render_area(clear_rect.rect)) {
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> rect_drop{};
            char diag[256];
            std::snprintf(diag, sizeof(diag),
                "EDEN_R08_CLEAR_SKIP reason=rect use=%u/%u/%u rect=%d,%d %ux%u area=%ux%u base=%u count=%u",
                use_color ? 1u : 0u, use_depth ? 1u : 0u, use_stencil ? 1u : 0u,
                clear_rect.rect.offset.x, clear_rect.rect.offset.y,
                static_cast<unsigned>(clear_rect.rect.extent.width),
                static_cast<unsigned>(clear_rect.rect.extent.height),
                static_cast<unsigned>(render_area.width),
                static_cast<unsigned>(render_area.height),
                static_cast<unsigned>(clear_base_layer),
                static_cast<unsigned>(clear_layer_count));
            R08DrawDiag(rect_drop, diag);
        }
#endif
        return;
    }

    const bool clear_covers_render_area =
        clear_rect.rect.offset.x == 0 && clear_rect.rect.offset.y == 0 &&
        clear_rect.rect.extent.width >= render_area.width &&
        clear_rect.rect.extent.height >= render_area.height;
    const bool can_defer_clear = ENABLE_DEFERRED_CLEAR && !regs.zpass_pixel_count_enable && (!regs.clear_control.use_scissor || clear_covers_render_area) &&
                                 clear_covers_all_layers &&
                                 !scheduler.IsRenderPassActive() &&
                                 (!use_color || color_full_channels) && ds_deferrable;
#ifdef PS5_NATIVE
    {
        static std::atomic<u32> decision_trace{};
        char diag[384];
        std::snprintf(diag, sizeof(diag),
            "EDEN_R08_CLEAR_DECISION use=%u/%u/%u mask=%u%u%u%u full=%u aspect=%u defer=%u base=%u count=%u fb_layers=%u area=%ux%u rect=%d,%d %ux%u covers=%u layers_all=%u rp_active=%u zpass=%u scissor=%u ds_ok=%u",
            use_color ? 1u : 0u, use_depth ? 1u : 0u, use_stencil ? 1u : 0u,
            regs.clear_surface.R ? 1u : 0u, regs.clear_surface.G ? 1u : 0u,
            regs.clear_surface.B ? 1u : 0u, regs.clear_surface.A ? 1u : 0u,
            color_full_channels ? 1u : 0u,
            (use_color && framebuffer->HasAspectColorBit(regs.clear_surface.RT)) ? 1u : 0u,
            can_defer_clear ? 1u : 0u, static_cast<unsigned>(clear_base_layer),
            static_cast<unsigned>(clear_layer_count),
            static_cast<unsigned>(framebuffer_layers),
            static_cast<unsigned>(render_area.width),
            static_cast<unsigned>(render_area.height),
            clear_rect.rect.offset.x, clear_rect.rect.offset.y,
            static_cast<unsigned>(clear_rect.rect.extent.width),
            static_cast<unsigned>(clear_rect.rect.extent.height),
            clear_covers_render_area ? 1u : 0u,
            clear_covers_all_layers ? 1u : 0u,
            scheduler.IsRenderPassActive() ? 1u : 0u,
            regs.zpass_pixel_count_enable ? 1u : 0u,
            regs.clear_control.use_scissor ? 1u : 0u,
            ds_deferrable ? 1u : 0u);
        R08DrawDiag(decision_trace, diag);
    }
#endif
    if (!can_defer_clear) {
        scheduler.RequestRenderpass(framebuffer);
    }

    query_cache.NotifySegment(true);
    query_cache.CounterEnable(VideoCommon::QueryType::ZPassPixelCount64, maxwell3d->regs.zpass_pixel_count_enable);
    UpdateViewportsState(regs);

    const u32 color_attachment = regs.clear_surface.RT;
    if (use_color && framebuffer->HasAspectColorBit(color_attachment)) {
        const auto format = VideoCore::Surface::PixelFormatFromRenderTargetFormat(regs.rt[color_attachment].format);
        bool is_integer = IsPixelFormatInteger(format);
        bool is_signed = IsPixelFormatSignedInteger(format);
        size_t int_size = PixelComponentSizeBitsInteger(format);
        VkClearValue clear_value{};
        if (!is_integer) {
            std::memcpy(clear_value.color.float32, regs.clear_color.data(), regs.clear_color.size() * sizeof(f32));
        } else if (!is_signed) {
            for (size_t i = 0; i < 4; i++)
                clear_value.color.uint32[i] = u32(f32(u64(int_size) << 1U) * regs.clear_color[i]);
        } else {
            for (size_t i = 0; i < 4; i++)
                clear_value.color.int32[i] = s32(f32(s64(int_size - 1) << 1) * (regs.clear_color[i] - 0.5f));
        }

        if (color_full_channels) {
            // A genuine full-attachment colour clear is the ONLY point from
            // which forced native samples may start. Never alter the guest
            // clear itself: the regular 1x image must remain usable if the
            // shadow cannot be allocated or the shader later samples its RT.
            const u32 requested = RequestedNativeMsaaSamples();
            const auto range = framebuffer->ColorAttachmentRange(color_attachment);
            const bool exact_single_colour =
                requested != 0 && (requested == 2 || requested == 4 ||
                                   requested == 8 || requested == 16) &&
                can_defer_clear && !ds_used && clear_layer_count == 1 &&
                framebuffer_layers == 1 &&
                color_attachment == 0 && framebuffer->NumColorBuffers() == 1 &&
                framebuffer->NumImages() == 1 &&
                framebuffer->Samples() == VK_SAMPLE_COUNT_1_BIT &&
                !framebuffer->HasAspectDepthBit() && !framebuffer->HasAspectStencilBit() &&
                range.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT &&
                range.baseMipLevel == 0 && range.levelCount == 1 &&
                range.baseArrayLayer == 0 && range.layerCount == 1 &&
                framebuffer->ColorAttachmentImage(0) != VK_NULL_HANDLE &&
                framebuffer->ColorAttachmentView(0) != VK_NULL_HANDLE;
            if (exact_single_colour) {
                NativeMsaaClear candidate{};
                candidate.target.guest_image = framebuffer->ColorAttachmentImage(0);
                candidate.target.guest_view = framebuffer->ColorAttachmentView(0);
                candidate.target.extent = render_area;
                candidate.target.guest_format = format;
                candidate.target.vk_format =
                    MaxwellToVK::SurfaceFormat(device, FormatType::Optimal, true, format).format;
                candidate.target.layers = 1;
                candidate.target.clear_entire_target = clear_covers_render_area;
                candidate.target.has_verified_guest_clear_color = true;
                candidate.target.guest_clear_color = clear_value;
                candidate.original_guest_framebuffer = framebuffer->Handle();
                if (candidate.target.vk_format != VK_FORMAT_UNDEFINED) {
                    native_msaa_clear = candidate;
                }
            }
            if (can_defer_clear) {
                scheduler.DeferColorClear(framebuffer, color_attachment, clear_value);
            } else {
                scheduler.Record([color_attachment, clear_value, clear_rect](vk::CommandBuffer cmdbuf) {
                    const VkClearAttachment attachment{
                        .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                        .colorAttachment = color_attachment,
                        .clearValue = clear_value,
                    };
                    cmdbuf.ClearAttachments(attachment, clear_rect);
                });
            }
        } else {
            u8 color_mask = u8(regs.clear_surface.R | regs.clear_surface.G << 1 | regs.clear_surface.B << 2 | regs.clear_surface.A << 3);
            Region2D dst_region = {
                Offset2D{.x = clear_rect.rect.offset.x, .y = clear_rect.rect.offset.y},
                Offset2D{.x = clear_rect.rect.offset.x + s32(clear_rect.rect.extent.width),
                         .y = clear_rect.rect.offset.y + s32(clear_rect.rect.extent.height)}};
            blit_image.ClearColor(framebuffer, regs.clear_surface.RT, color_mask, regs.clear_color, dst_region);
        }
    }

    if (!use_depth && !use_stencil) {
        if (native_msaa_clear) {
            native_msaa_clear->command_serial = scheduler.RecordedCommandSerial();
        }
        return;
    }
    VkImageAspectFlags aspect_flags = 0;
    if (use_depth && framebuffer->HasAspectDepthBit()) {
        aspect_flags |= VK_IMAGE_ASPECT_DEPTH_BIT;
    }
    if (use_stencil && framebuffer->HasAspectStencilBit()) {
        aspect_flags |= VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    if (aspect_flags == 0) {
#ifdef PS5_NATIVE
        {
            static std::atomic<u32> aspect_drop{};
            char diag[192];
            std::snprintf(diag, sizeof(diag),
                "EDEN_R08_CLEAR_SKIP reason=aspect use=%u/%u/%u depth_bit=%u stencil_bit=%u",
                use_color ? 1u : 0u, use_depth ? 1u : 0u, use_stencil ? 1u : 0u,
                framebuffer->HasAspectDepthBit() ? 1u : 0u,
                framebuffer->HasAspectStencilBit() ? 1u : 0u);
            R08DrawDiag(aspect_drop, diag);
        }
#endif
        return;
    }

    if (use_stencil && framebuffer->HasAspectStencilBit() && regs.stencil_front_mask != 0xFF &&
        regs.stencil_front_mask != 0) {
        Region2D dst_region = {
            Offset2D{.x = clear_rect.rect.offset.x, .y = clear_rect.rect.offset.y},
            Offset2D{.x = clear_rect.rect.offset.x + s32(clear_rect.rect.extent.width),
                     .y = clear_rect.rect.offset.y + s32(clear_rect.rect.extent.height)}};
        blit_image.ClearDepthStencil(framebuffer, use_depth, regs.clear_depth,
                                     u8(regs.stencil_front_mask), regs.clear_stencil,
                                     regs.stencil_front_func_mask, dst_region);
    } else if (can_defer_clear) {
        VkClearValue ds_value{};
        ds_value.depthStencil.depth = regs.clear_depth;
        ds_value.depthStencil.stencil = regs.clear_stencil;
        scheduler.DeferDepthStencilClear(framebuffer, ds_value);
    } else {
        scheduler.Record([clear_depth = regs.clear_depth, clear_stencil = regs.clear_stencil,
                          clear_rect, aspect_flags](vk::CommandBuffer cmdbuf) {
            VkClearAttachment attachment;
            attachment.aspectMask = aspect_flags;
            attachment.colorAttachment = 0;
            attachment.clearValue.depthStencil.depth = clear_depth;
            attachment.clearValue.depthStencil.stencil = clear_stencil;
            cmdbuf.ClearAttachments(attachment, clear_rect);
        });
    }
}

namespace {
constexpr VkMemoryBarrier COMPUTE_WRITE_BARRIER{
    .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
    .pNext = nullptr,
    .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
    .dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                     VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT |
                     VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                     VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
};
constexpr VkMemoryBarrier COMPUTE_INPUT_BARRIER{
    .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
    .pNext = nullptr,
    .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
    .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
};
constexpr VkPipelineStageFlags COMPUTE_CONSUMER_STAGES =
    VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
    VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
    VK_PIPELINE_STAGE_TRANSFER_BIT;
} // namespace


#ifdef PS5_NATIVE
namespace {
// Native QMD shader metadata reads authenticated channel TIC records.
// Vulkan images/samplers still fail closed until shared TextureCache binding.
class NativeQmdTextureMetadata final : public Shader::Environment {
public:
    NativeQmdTextureMetadata(Tegra::MemoryManager& memory,
                             const Tegra::Engines::KeplerCompute::Regs& regs,
                             bool linked)
        : gpu_memory{memory},
          tables{.tic_base = regs.tic.Address(),
                 .tsc_base = regs.tsc.Address(),
                 .tic_limit = regs.tic.limit,
                 .tsc_limit = regs.tsc.limit,
                 .linked_tsc = linked},
          texture_cbuf{regs.tex_cb_index} {
        stage = Shader::Stage::Compute;
        start_address = 0;
    }

    u64 ReadInstruction(u32) override {
        throw std::runtime_error{"native code must be translated"};
    }
    u32 ReadCbufValue(u32, u32) override {
        throw std::runtime_error{"QMD CBUF owner missing"};
    }
    Shader::TextureType ReadTextureType(u32 handle) override {
        const auto entry = ReadTic(handle);
        switch (entry.texture_type) {
        case Tegra::Texture::TextureType::Texture1D:
            return Shader::TextureType::Color1D;
        case Tegra::Texture::TextureType::Texture2D:
        case Tegra::Texture::TextureType::Texture2DNoMipmap:
            return entry.normalized_coords ? Shader::TextureType::Color2D
                                           : Shader::TextureType::Color2DRect;
        case Tegra::Texture::TextureType::Texture3D:
            return Shader::TextureType::Color3D;
        case Tegra::Texture::TextureType::TextureCubemap:
            return Shader::TextureType::ColorCube;
        case Tegra::Texture::TextureType::Texture1DArray:
            return Shader::TextureType::ColorArray1D;
        case Tegra::Texture::TextureType::Texture2DArray:
            return Shader::TextureType::ColorArray2D;
        case Tegra::Texture::TextureType::Texture1DBuffer:
            return Shader::TextureType::Buffer;
        case Tegra::Texture::TextureType::TextureCubeArray:
            return Shader::TextureType::ColorArrayCube;
        default:
            throw std::runtime_error{"unsupported native Compute texture type"};
        }
    }
    Shader::TexturePixelFormat ReadTexturePixelFormat(u32 handle) override {
        const auto format = ReadNativePixelFormat(handle);
        // Surface and shader formats share the same numeric prefix only.
        // ETC2/EAC extend Surface before depth formats; a whole-enum cast
        // would turn valid depth TICs into the wrong shader pixel format.
        static_assert(static_cast<u32>(VideoCore::Surface::PixelFormat::E5B9G9R9_FLOAT) ==
                      static_cast<u32>(Shader::TexturePixelFormat::E5B9G9R9_FLOAT));
        if (format <= VideoCore::Surface::PixelFormat::E5B9G9R9_FLOAT)
            return static_cast<Shader::TexturePixelFormat>(format);
        switch (format) {
        case VideoCore::Surface::PixelFormat::D32_FLOAT:
            return Shader::TexturePixelFormat::D32_FLOAT;
        case VideoCore::Surface::PixelFormat::D16_UNORM:
            return Shader::TexturePixelFormat::D16_UNORM;
        case VideoCore::Surface::PixelFormat::X8_D24_UNORM:
            return Shader::TexturePixelFormat::X8_D24_UNORM;
        case VideoCore::Surface::PixelFormat::S8_UINT:
            return Shader::TexturePixelFormat::S8_UINT;
        case VideoCore::Surface::PixelFormat::D24_UNORM_S8_UINT:
            return Shader::TexturePixelFormat::D24_UNORM_S8_UINT;
        case VideoCore::Surface::PixelFormat::S8_UINT_D24_UNORM:
            return Shader::TexturePixelFormat::S8_UINT_D24_UNORM;
        case VideoCore::Surface::PixelFormat::D32_FLOAT_S8_UINT:
            return Shader::TexturePixelFormat::D32_FLOAT_S8_UINT;
        default:
            throw std::runtime_error{"unsupported native Compute shader pixel format"};
        }
    }
    bool IsTexturePixelFormatInteger(u32 handle) override {
        // Check the real Surface format, not a shader enum reinterpreted back.
        return VideoCore::Surface::IsPixelFormatInteger(ReadNativePixelFormat(handle));
    }
    u32 ReadViewportTransformState() override { return 0; }
    u32 TextureBoundBuffer() const override { return texture_cbuf; }
    u32 LocalMemorySize() const override { return 0; }
    u32 SharedMemorySize() const override { return 0; }
    std::array<u32, 3> WorkgroupSize() const override { return {1, 1, 1}; }
    bool HasHLEMacroState() const override { return false; }
    std::optional<Shader::ReplaceConstant> GetReplaceConstBuffer(u32, u32) override {
        return std::nullopt;
    }
    void Dump(u64, u64) override {}

private:
    VideoCore::Surface::PixelFormat ReadNativePixelFormat(u32 handle) const {
        const auto entry = ReadTic(handle);
        const auto format = VideoCommon::PixelFormatFromTextureInfo(
            entry.format, entry.r_type, entry.g_type, entry.b_type,
            entry.a_type, entry.srgb_conversion);
        if (format == VideoCore::Surface::PixelFormat::Invalid)
            throw std::runtime_error{"unsupported native Compute texture format"};
        return format;
    }

    Tegra::Texture::TICEntry ReadTic(u32 raw_handle) const {
        // Shader translation only needs the TIC format/dimension, never a
        // fabricated Vulkan view. Native channel registers provide the
        // real table address; the GMMU reader checks the complete 32 bytes.
        Shader::Ampere::NativeQmdResourcePlan plan{};
        plan.requires_tic_tsc = true;
        Shader::Ampere::NativeQmdImageHandle word{};
        word.kind = Shader::Ampere::NativeQmdImageKind::StorageImage;
        word.primary_word = raw_handle;
        plan.image_handles.push_back(word);
        const auto captured = tables.Capture(
            plan, [this](u64 address, void* destination, std::size_t bytes) {
                return VideoCommon::ReadNs2GpuShader(
                    &gpu_memory, address, destination, bytes);
            });
        if (!captured || captured->size() != 1)
            throw std::runtime_error{"native Compute TIC unavailable or unmapped"};
        Tegra::Texture::TICEntry entry{};
        static_assert(sizeof(entry) == sizeof((*captured)[0].tic_words));
        std::memcpy(&entry, (*captured)[0].tic_words.data(), sizeof(entry));
        // Native-tiled TICs reuse the legacy base-layer bit fields for
        // other header data, exactly like TextureViewHeader() assumes.
        if (gpu_memory.UsesNativeTiling())
            Shader::Ampere::NativeQmdClearTicBaseLayer(entry);
        if (Shader::Ampere::NativeQmdTicIsNull(entry)) {
            // Match GenericEnvironment::ReadTextureInfo for an unbound TIC
            // (all-zero or format and address zero). Compile against the
            // shared 2D A8B8G8R8 UNORM placeholder; admission and binding
            // map a zero-address TIC to a Vulkan null descriptor, never to
            // a guest-backed image, so no layout or GMMU span is required.
            Tegra::Texture::NormalizeEmptyTexture(entry);
            return entry;
        }
        // Shader metadata must not be translated from a TIC the later
        // shared TextureCache cannot admit. Reject an invalid format layout,
        // MSAA mode or overflow budget before spending CPU on native SPIR-V.
        if (!Shader::Ampere::NativeQmdTicLayoutSupported(entry)) {
            throw std::runtime_error(
                std::string{"unsupported native Compute TIC layout reason="} +
                Shader::Ampere::NativeQmdTicLayoutFailureReason(entry) +
                " hdr=" + std::to_string(static_cast<u32>(entry.header_version.Value())) +
                " type=" + std::to_string(static_cast<u32>(entry.texture_type.Value())) +
                " addr=" + std::to_string(entry.Address()) +
                " dim=" + std::to_string(entry.Width()) + "x" +
                std::to_string(entry.Height()) + "x" + std::to_string(entry.Depth()) +
                " mips=" + std::to_string(static_cast<u32>(entry.res_min_mip_level.Value())) +
                "/" + std::to_string(static_cast<u32>(entry.res_max_mip_level.Value())) +
                "/" + std::to_string(static_cast<u32>(entry.max_mip_level.Value())) +
                " base=" + std::to_string(static_cast<u32>(entry.BaseLayer())) +
                " msaa=" + std::to_string(static_cast<u32>(entry.msaa_mode.Value())) +
                " fmt=" + std::to_string(static_cast<u32>(entry.format.Value())) +
                " r=" + std::to_string(static_cast<u32>(entry.r_type.Value())) +
                " g=" + std::to_string(static_cast<u32>(entry.g_type.Value())) +
                " b=" + std::to_string(static_cast<u32>(entry.b_type.Value())) +
                " a=" + std::to_string(static_cast<u32>(entry.a_type.Value())) +
                " srgb=" + std::to_string(static_cast<u32>(entry.srgb_conversion.Value())));
        }
        return entry;
    }
    Tegra::MemoryManager& gpu_memory;
    Shader::Ampere::NativeQmdTextureTables tables;
    u32 texture_cbuf{};
};

// Lichii nx2 17bdc83c: reinterpret pairs of R16 texels as one R32ui
// storage texel through a transfer buffer, never a format-incompatible view.
// Encore keeps the temporary allocations with the QMD fence-owned pins.
struct NativePackedR16 {
    VkImage original{};
    vk::Image image;
    vk::ImageView view;
    vk::Buffer bridge;
    VkExtent2D extent{};
    VideoCommon::ImageViewId cache_view{};
    u64 guest_cpu_address{};
    u64 guest_bytes{};

    [[nodiscard]] bool Overlaps(u64 address, u64 bytes) const {
        if (!bytes) return false;
        return address >= guest_cpu_address ? address - guest_cpu_address < guest_bytes
                                            : guest_cpu_address - address < bytes;
    }
};

const Image* NativePackedR16Backing(const ImageView& view, const Device& device) {
    using VideoCommon::ImageFlagBits;
    const auto* image = view.NativeBackingImage();
    if (!image || view.format != VideoCore::Surface::PixelFormat::R16_FLOAT ||
        (view.type != VideoCommon::ImageViewType::e2D &&
         view.type != VideoCommon::ImageViewType::Rect) ||
        !view.size.width || (view.size.width % 2) || !view.size.height ||
        view.size.depth != 1 || view.Samples() != VK_SAMPLE_COUNT_1_BIT ||
        view.range.base.level != 0 || view.range.base.layer != 0 ||
        view.range.extent.layers != 1 || view.range.extent.levels != 1 ||
        view.IsRescaled() || image->info.is_sparse ||
        image->info.type != VideoCommon::ImageType::e2D ||
        static_cast<u32>(image->flags & (ImageFlagBits::Sparse | ImageFlagBits::Converted |
            ImageFlagBits::Remapped | ImageFlagBits::CpuModified | ImageFlagBits::IsDecoding)) ||
        image->info.resources.levels != 1 || image->info.resources.layers != 1 ||
        image->info.size.width != view.size.width ||
        image->info.size.height != view.size.height || image->info.size.depth != 1 ||
        image->info.format != VideoCore::Surface::PixelFormat::R16_FLOAT ||
        view.ImageHandle() != image->Handle() ||
        MaxwellToVK::SurfaceFormat(device, FormatType::Optimal, true,
            image->info.format).format != VK_FORMAT_R16_SFLOAT ||
        (image->UsageFlags() & (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)) !=
            (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
        !device.IsFormatSupported(VK_FORMAT_R16_SFLOAT,
            VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT,
            FormatType::Optimal) ||
        !device.IsFormatSupported(VK_FORMAT_R32_UINT,
            VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT, FormatType::Optimal)) {
        return nullptr;
    }
    return image;
}

std::shared_ptr<NativePackedR16> CreateNativePackedR16(
    const ImageView& view, VideoCommon::ImageViewId id, const Image& original,
    const Device& device, MemoryAllocator& memory_allocator) {
    auto owner = std::make_shared<NativePackedR16>();
    owner->original = original.Handle();
    owner->extent = {view.size.width / 2, view.size.height};
    owner->cache_view = id;
    owner->guest_cpu_address = original.cpu_addr;
    owner->guest_bytes = original.guest_size_bytes;
    owner->image = memory_allocator.CreateImage(VkImageCreateInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_R32_UINT,
        .extent = {owner->extent.width, owner->extent.height, 1},
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                 VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    });
    owner->bridge = memory_allocator.CreateBuffer(VkBufferCreateInfo{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = u64{view.size.width} * view.size.height * 2,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    }, MemoryUsage::DeviceLocal);
    owner->view = device.GetLogical().CreateImageView(VkImageViewCreateInfo{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = *owner->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R32_UINT,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1},
    });
    return owner;
}

void CopyNativePackedR16(vk::CommandBuffer cmdbuf, const NativePackedR16& shadow, bool unpack) {
    const VkImage src{unpack ? *shadow.image : shadow.original};
    const VkImage dst{unpack ? shadow.original : *shadow.image};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const std::array pre{
        VkImageMemoryBarrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_GENERAL,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = src,
            .subresourceRange = range,
        },
        VkImageMemoryBarrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = unpack ? VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT : 0U,
            .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = unpack ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,
            .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = dst,
            .subresourceRange = range,
        },
    };
    const VkBufferMemoryBarrier bridge_reuse{
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
        .srcAccessMask = unpack ? VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT : 0U,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = *shadow.bridge,
        .offset = 0,
        .size = VK_WHOLE_SIZE,
    };
    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0, {}, bridge_reuse, pre);
    const VkBufferImageCopy src_copy{
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {shadow.extent.width * (unpack ? 1U : 2U), shadow.extent.height, 1},
    };
    const VkBufferImageCopy dst_copy{
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
        .imageExtent = {shadow.extent.width * (unpack ? 2U : 1U), shadow.extent.height, 1},
    };
    cmdbuf.CopyImageToBuffer(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, *shadow.bridge, src_copy);
    const VkMemoryBarrier bridge_barrier{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
    };
    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0, bridge_barrier);
    cmdbuf.CopyBufferToImage(*shadow.bridge, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, dst_copy);
    const std::array post{
        VkImageMemoryBarrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = src,
            .subresourceRange = range,
        },
        VkImageMemoryBarrier{
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = dst,
            .subresourceRange = range,
        },
    };
    cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                           0, {}, {}, post);
}
} // namespace

namespace {
// Report the first rejected native QMD3 compute step with its source line.
// The line identifies the exact branch in the built revision.
[[nodiscard]] bool NativeComputeReject(int line) {
    static std::atomic<u32> logged{};
    const auto count = logged.fetch_add(1, std::memory_order_relaxed) + 1;
    if (count <= 16 || (count & (count - 1)) == 0) {
        LOG_WARNING(Render_Vulkan, "EDEN_NS2_COMPUTE_NATIVE_REJECT line={}", line);
#ifdef PS5_NATIVE
        std::fprintf(stderr, "EDEN_NS2_COMPUTE_NATIVE_REJECT line=%d\n", line);
#endif
    }
    return false;
}

#ifdef PS5_NATIVE
// Bounded per-category diagnostics for the remaining silent native compute
// refuses. These helpers print and never change admission or control flow.
void NativeComputeDiag(std::atomic<u32>& counter, const char* tag,
                       const char* detail) {
    const u32 n = counter.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 16 || (n & (n - 1)) == 0) {
        std::fprintf(stderr, "%s count=%u %s\n", tag, n, detail);
        std::fflush(stderr);
    }
}

void NativeComputeFinalDiag(u64 program, const char* stage, const char* reason,
                            u64 a = 0, u64 b = 0) {
    static std::atomic<u32> counter{};
    const u32 n = counter.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 16 || (n & (n - 1)) == 0) {
        std::fprintf(stderr,
                     "EDEN_NS2_COMPUTE_FINAL_REJECT count=%u program=%016llx "
                     "stage=%s reason=%s a=%llu b=%llu\n",
                     n, static_cast<unsigned long long>(program), stage, reason,
                     static_cast<unsigned long long>(a),
                     static_cast<unsigned long long>(b));
        std::fflush(stderr);
    }
}
#endif
} // namespace

bool RasterizerVulkan::DispatchNativeCompute(const Tegra::NativeComputeLaunch& launch) {
    auto& registry = Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
    // ChannelStateCache binds a KeplerCompute pointer; only native process
    // tickets authorize dereference, and the channel may be unbound.
    if (!kepler_compute) return NativeComputeReject(__LINE__);
    const auto ticket = registry.CaptureComputeTicket(kepler_compute);
    if (!ticket) return NativeComputeReject(__LINE__);

    // Query physical-device limits once during rasterizer construction.
    // Refuse invalid local sizes or shared-memory requests before expensive
    // Ampere capture, SPIR-V compilation and Vulkan pipeline allocation.
    const auto& limits = native_compute_device_limits;
    const Tegra::NativeComputeDeviceLimits host_limits{
        {limits.maxComputeWorkGroupCount[0], limits.maxComputeWorkGroupCount[1],
         limits.maxComputeWorkGroupCount[2]},
        {limits.maxComputeWorkGroupSize[0], limits.maxComputeWorkGroupSize[1],
         limits.maxComputeWorkGroupSize[2]},
        limits.maxComputeWorkGroupInvocations, limits.maxComputeSharedMemorySize,
    };
    if (!Tegra::NativeComputeLaunchWithinDeviceLimits(launch, host_limits)) {
#ifdef PS5_NATIVE
        static std::atomic<u32> limit_rejects{};
        const auto n = limit_rejects.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 16 || (n & (n - 1)) == 0)
            std::fprintf(stderr,
                "EDEN_NS2_COMPUTE_LIMIT_REJECT count=%u block=%u,%u,%u shared=%u "
                "max_grid=%u,%u,%u max_block=%u,%u,%u max_inv=%u max_shared=%u\n",
                n, launch.block[0], launch.block[1], launch.block[2],
                launch.shared_bytes, host_limits.max_grid[0],
                host_limits.max_grid[1], host_limits.max_grid[2],
                host_limits.max_block[0], host_limits.max_block[1],
                host_limits.max_block[2], host_limits.max_invocations,
                host_limits.max_shared_bytes);
#endif
        return NativeComputeReject(__LINE__);
    }
    // A native program must be captured through the authenticated GMMU;
    // never pass Ampere words through CurrentComputePipeline (Maxwell).
    FlushWork();
    gpu_memory->FlushCaching();
    auto cache = registry.AcquireComputeTranslationCache(kepler_compute, *ticket);
    if (!cache) return NativeComputeReject(__LINE__);
    try {
        Shader::Ampere::NativeQmdContiguousSpanCache contiguous_spans;
        Shader::Ampere::NativeQmdComputeCbufCapture cbuf_capture{
            &launch, VideoCommon::ReadNs2GpuShader, gpu_memory};
        auto captured = Shader::Ampere::CaptureNativeComputeShaderChecked(
            launch.program_address, VideoCommon::ReadNs2GpuShader,
            gpu_memory, Shader::Ampere::ReadNativeQmdComputeCaptureCbuf,
            &cbuf_capture, cache.get());
        if (!captured.Ready() || !registry.IsComputeCurrent(kepler_compute, *ticket)) {
#ifdef PS5_NATIVE
            static std::atomic<u32> capture_rejects{};
            const auto n = capture_rejects.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 16 || (n & (n - 1)) == 0) {
                std::array<u32, 4> lowered{};
                if (captured.failed_lowering_instruction)
                    lowered = *captured.failed_lowering_instruction;
                std::fprintf(stderr,
                    "EDEN_NS2_COMPUTE_CAPTURE_REJECT count=%u status=%u image=%u "
                    "lowering=%u failed_offset=%u bytes=%u offset=%u instruction=%u "
                    "words=%08X,%08X,%08X,%08X current=%u\n",
                    n, static_cast<u32>(captured.status),
                    static_cast<u32>(captured.image.status),
                    static_cast<u32>(captured.image.lowering_status),
                    captured.image.failed_native_offset,
                    captured.captured_native_bytes, captured.first_error_offset,
                    static_cast<unsigned>(captured.failed_lowering_instruction.has_value()),
                    lowered[0], lowered[1], lowered[2], lowered[3],
                    static_cast<unsigned>(registry.IsComputeCurrent(kepler_compute, *ticket)));
            }
#endif
            return NativeComputeReject(__LINE__);
        }
        auto qmd_context = std::make_unique<Shader::Ampere::NativeQmdComputeEnvironment>(
            launch, VideoCommon::ReadNs2GpuShader, gpu_memory,
            std::make_unique<NativeQmdTextureMetadata>(
                *gpu_memory, kepler_compute->regs, launch.linked_tsc));
        auto* const resource_owner = qmd_context.get();
        auto environment = Shader::Ampere::NativeMaxwellEnvironment::CreateComputeOwned(
            std::move(qmd_context), std::move(captured.image));
        if (!environment) return NativeComputeReject(__LINE__);
        auto compiled = pipeline_cache.CompileNativeComputeSpirvCached(
            *environment, *resource_owner, Tegra::NativeComputeEnabledCbufMask(launch));
        if (!compiled.ComputeMetadataReady()) {
            static std::atomic<u32> compile_logs{};
            const auto count = compile_logs.fetch_add(1, std::memory_order_relaxed) + 1;
            if (count <= 16 || (count & (count - 1)) == 0) {
                const int reason_length = static_cast<int>(
                    (std::min)(compiled.diagnostic.size(), std::size_t{192}));
                LOG_WARNING(Render_Vulkan,
                    "EDEN_NS2_COMPUTE_COMPILE_REJECT count={} status={} reason={}",
                    count, static_cast<u32>(compiled.status), compiled.diagnostic);
#ifdef PS5_NATIVE
                std::fprintf(stderr,
                    "EDEN_NS2_COMPUTE_COMPILE_REJECT count=%u status=%u reason=%.*s\n",
                    count, static_cast<u32>(compiled.status), reason_length,
                    compiled.diagnostic.data());
#endif
            }
            return NativeComputeReject(__LINE__);
        }
        Shader::Ampere::NativeQmdPlanDiagnostic plan_diag{};
        auto resources = resource_owner->BuildResourcePlan(*compiled.info, &plan_diag);
        if (resources) {
            resources->null_storage_allowed = compiled.native_guarded_only_storage;
            resources->native_tiling = gpu_memory->UsesNativeTiling();
        }
        const bool compute_current =
            registry.IsComputeCurrent(kepler_compute, *ticket);
        if (!resources || !compute_current) {
#ifdef PS5_NATIVE
            static std::atomic<u32> plan_rejects{};
            const auto n = plan_rejects.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 16 || (n & (n - 1)) == 0)
                std::fprintf(stderr,
                    "EDEN_NS2_COMPUTE_PLAN_REJECT count=%u resources=%u current=%u "
                    "reason=%s mask=%02x declared=%02x enabled=%02x indirect=%u "
                    "kind=%u desc=%u+%u bank=%u off=%u cbuf_size=%u cbuf_used=%u "
                    "cbuf_enabled=%u storage=%u images=%u nvn=%04x/%04x routes=%u "
                    "uniform=%u used_slot=%u known=%u written=%u "
                    "rec=%08x,%08x,%08x,%08x unk=%u:%08x,%08x,%08x,%08x\n",
                    n, resources ? 1U : 0U, compute_current ? 1U : 0U,
                    resources ? "none" : plan_diag.reason,
                    plan_diag.shader_mask, plan_diag.declared_mask,
                    plan_diag.enabled_mask, plan_diag.cbuf_indirect,
                    plan_diag.descriptor_count, plan_diag.desc_index,
                    plan_diag.desc_count, plan_diag.bank, plan_diag.offset,
                    plan_diag.cbuf_size, plan_diag.cbuf_used,
                    plan_diag.cbuf_enabled, plan_diag.storage_slots,
                    plan_diag.image_slots, plan_diag.nvn_used,
                    plan_diag.nvn_base, plan_diag.routes_ok,
                    plan_diag.has_uniform_bank, plan_diag.has_used_slot,
                    plan_diag.known_size, plan_diag.is_written,
                    plan_diag.record_lo, plan_diag.record_hi,
                    plan_diag.record_bytes, plan_diag.record_tag,
                    plan_diag.unknown_index, plan_diag.unknown_lo,
                    plan_diag.unknown_hi, plan_diag.unknown_bytes,
                    plan_diag.unknown_tag);
#endif
            return NativeComputeReject(__LINE__);
        }
        // The production Vulkan path must enforce the SAME authenticated
        // atomic byte extents as the captured-QMD compiler. A successful
        // SPIR-V module alone does not prove a dynamic atomic stays within
        // its real, writable GMMU-backed SSBO. Reject before any image,
        // descriptor or pipeline is allocated; never round the offset down.
        if (!Shader::Ampere::NativeQmdAtomicSpansFitBindings(
                std::span<const Shader::Ampere::NativeAtomicSpan>{
                    compiled.native_atomic_spans.data(),
                    compiled.native_atomic_spans.size()},
                resources->storage_buffers, resources->null_storage_allowed)) {
#ifdef PS5_NATIVE
            static std::atomic<u32> span_rejects{};
            const auto n = span_rejects.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 16 || (n & (n - 1)) == 0) {
                const auto& spans = compiled.native_atomic_spans;
                const auto& bindings = resources->storage_buffers;
                std::fprintf(stderr,
                    "EDEN_NS2_COMPUTE_ATOMIC_SPAN_REJECT count=%u program=%016llx "
                    "spans=%zu bindings=%zu\n",
                    n, static_cast<unsigned long long>(launch.program_address),
                    spans.size(), bindings.size());
                const std::size_t shown = (std::min)(spans.size(), std::size_t{8});
                for (std::size_t i = 0; i < shown; ++i) {
                    const auto& span = spans[i];
                    if (span.binding >= bindings.size()) {
                        std::fprintf(stderr,
                            "EDEN_NS2_COMPUTE_ATOMIC_SPAN[%zu] binding=%u width=%u "
                            "offset=%u runtime=%u guarded=%u binding_out_of_range\n",
                            i, span.binding, span.width, span.offset,
                            span.runtime_bounded ? 1U : 0U,
                            span.runtime_guarded ? 1U : 0U);
                        continue;
                    }
                    const auto& storage = bindings[span.binding];
                    constexpr u64 gpu_limit = u64{1} << 49;
                    const bool null_allowed =
                        span.binding < 64 &&
                        ((resources->null_storage_allowed >> span.binding) & 1U) != 0 &&
                        !storage.known_size && storage.is_written &&
                        storage.gpu_address == 0 && storage.bytes == 0;
                    const bool fits =
                        (span.width == 4 || span.width == 8) &&
                        (span.offset & (span.width - 1U)) == 0 &&
                        (null_allowed ? span.runtime_guarded :
                         (storage.known_size && storage.is_written &&
                          storage.gpu_address &&
                          (storage.gpu_address & (span.width - 1U)) == 0 &&
                          storage.gpu_address < gpu_limit &&
                          storage.bytes <= gpu_limit - storage.gpu_address &&
                          storage.bytes >= span.width &&
                          (span.runtime_guarded ||
                           span.offset <= storage.bytes - span.width)));
                    std::fprintf(stderr,
                        "EDEN_NS2_COMPUTE_ATOMIC_SPAN[%zu] binding=%u width=%u "
                        "offset=%u runtime=%u guarded=%u known=%u written=%u "
                        "null=%u rec=%08x,%08x "
                        "addr=%016llx bytes=%u fits=%u\n",
                        i, span.binding, span.width, span.offset,
                        span.runtime_bounded ? 1U : 0U,
                        span.runtime_guarded ? 1U : 0U,
                        storage.known_size ? 1U : 0U,
                        storage.is_written ? 1U : 0U,
                        null_allowed ? 1U : 0U,
                        storage.record_bytes, storage.record_tag,
                        static_cast<unsigned long long>(storage.gpu_address),
                        storage.bytes, fits ? 1U : 0U);
                }
            }
#endif
            return NativeComputeReject(__LINE__);
        }
        // Match the authentic TIC/TSC handle order and write permissions
        // to the emitted SPIR-V reflection before any Vulkan cache access.
        if (!Shader::Ampere::NativeQmdImageLayoutMatches(*compiled.info, *resources)) {
#ifdef PS5_NATIVE
            static std::atomic<u32> image_layout_rejects{};
            char detail[320];
            std::snprintf(detail, sizeof(detail),
                "program=%016llx handles=%zu texel_bufs=%zu image_bufs=%zu "
                "textures=%zu images=%zu requires_tic=%u native_tiling=%u",
                static_cast<unsigned long long>(launch.program_address),
                resources->image_handles.size(),
                compiled.info->texture_buffer_descriptors.size(),
                compiled.info->image_buffer_descriptors.size(),
                compiled.info->texture_descriptors.size(),
                compiled.info->image_descriptors.size(),
                resources->requires_tic_tsc ? 1U : 0U,
                resources->native_tiling ? 1U : 0U);
            NativeComputeDiag(image_layout_rejects,
                              "EDEN_NS2_COMPUTE_IMAGELAYOUT_REJECT", detail);
#endif
            return NativeComputeReject(__LINE__);
        }
        std::vector<NativeComputeImageBinding> native_images;
        std::vector<NativeComputeTexelBinding> native_texels;
        std::shared_ptr<NativePackedR16> packed_r16;
        // Keep the original guest TIC/TSC bytes across descriptor staging.
        // A channel epoch alone does not protect writable descriptor tables
        // while ConfigureNative records Vulkan bind operations.
        std::optional<Shader::Ampere::NativeQmdTextureTables> staged_image_tables;
        std::optional<std::vector<Shader::Ampere::NativeQmdImageTableRecord>>
            staged_image_records;
        // Authenticate the full table records as well as QMD CBUF handles.
        // This only proves mapped metadata, not usable Vulkan images. Keep
        // the image path closed until TextureCache owns the views/samplers.
        if (resources->requires_tic_tsc) {
            // A reflected TIC/TSC does not waive the real CBUF/SSBO ABI.
            // Reject unknown bounds and missing guest storage BEFORE any
            // image-table snapshot. Vulkan image descriptor publication is
            // still gated on the shared texture-cache GPU lifetime owner.
            // Match ConfigureNative's actual BufferCache admission:
            // full 4 KiB GMMU coverage AND one contiguous CPU-backed span.
            // IsFullyMappedRange alone is insufficient when later Vulkan
            // staging requires a single real backing allocation.
            if (!resources->ValidateGpuBufferMappings(
                    [this, &contiguous_spans](u64 address, u32 bytes) {
                        return contiguous_spans.Validate(
                            address, bytes, [this](u64 page) {
                                return gpu_memory->GpuToCpuAddress(page);
                            });
                    })) {
#ifdef PS5_NATIVE
                static std::atomic<u32> bufmap_rejects{};
                const auto mapped = [this, &contiguous_spans](u64 address, u32 bytes) {
                    return contiguous_spans.Validate(
                        address, bytes, [this](u64 page) {
                            return gpu_memory->GpuToCpuAddress(page);
                        });
                };
                const char* kind = "plan";
                u32 index = 0;
                u64 fail_address = 0;
                u32 fail_bytes = 0;
                for (u32 i = 0; i < resources->uniform_buffers.size(); ++i) {
                    const auto& uniform = resources->uniform_buffers[i];
                    if (!mapped(uniform.gpu_address, uniform.bytes)) {
                        kind = "uniform";
                        index = i;
                        fail_address = uniform.gpu_address;
                        fail_bytes = uniform.bytes;
                        break;
                    }
                }
                if (kind[0] == 'p') {
                    for (u32 i = 0; i < resources->storage_buffers.size(); ++i) {
                        if (resources->StorageNullAllowed(i)) continue;
                        const auto& storage = resources->storage_buffers[i];
                        if (!mapped(storage.gpu_address, storage.bytes)) {
                            kind = "storage";
                            index = i;
                            fail_address = storage.gpu_address;
                            fail_bytes = storage.bytes;
                            break;
                        }
                    }
                }
                char detail[384];
                std::snprintf(detail, sizeof(detail),
                    "program=%016llx kind=%s index=%u addr=%016llx bytes=%u "
                    "uniforms=%zu storages=%zu tic=%u mem=%u global=%u "
                    "resolved=%u nullmask=%016llx",
                    static_cast<unsigned long long>(launch.program_address),
                    kind, index, static_cast<unsigned long long>(fail_address),
                    fail_bytes, resources->uniform_buffers.size(),
                    resources->storage_buffers.size(),
                    resources->requires_tic_tsc ? 1U : 0U,
                    resources->requires_memory_layout ? 1U : 0U,
                    resources->uses_global_memory ? 1U : 0U,
                    resources->global_layout_resolved ? 1U : 0U,
                    static_cast<unsigned long long>(resources->null_storage_allowed));
                NativeComputeDiag(bufmap_rejects,
                                  "EDEN_NS2_COMPUTE_BUFMAP_REJECT", detail);
#endif
                return NativeComputeReject(__LINE__);
            }
            const auto& regs = kepler_compute->regs;
            const Shader::Ampere::NativeQmdTextureTables tables{
                .tic_base = regs.tic.Address(),
                .tsc_base = regs.tsc.Address(),
                .tic_limit = regs.tic.limit,
                .tsc_limit = regs.tsc.limit,
                .linked_tsc = launch.linked_tsc};
            // Source records are not image views. Admit only guest layouts
            // with a real, complete 49-bit GMMU backing that the single
            // TextureCache can eventually own. Do not reuse the NS1-only
            // IsValidEntry's <40-bit check or GpuToCpuAddress(addr, size),
            // which can succeed when only ONE page is mapped.
            Shader::Ampere::NativeQmdAdmitDiagnostic admit_diag{};
            const char* admit_reason{"none"};
            auto descriptors = tables.CaptureAdmissible(
                *resources,
                [this](u64 address, void* bytes, std::size_t size) {
                    return VideoCommon::ReadNs2GpuShader(
                        gpu_memory, address, bytes, size);
                },
                [this, &admit_reason, &contiguous_spans](const Tegra::Texture::TICEntry& tic) {
                    // Native TIC headers reuse the legacy base-layer fields.
                    const auto view_tic = VideoCommon::TextureViewHeader(
                        tic, gpu_memory->UsesNativeTiling());
                    // PixelFormat::Invalid must be refused BEFORE ImageInfo
                    // invokes block-size and mip-stride calculations.
                    const auto format = VideoCommon::PixelFormatFromTextureInfo(
                        view_tic.format, view_tic.r_type, view_tic.g_type, view_tic.b_type,
                        view_tic.a_type, view_tic.srgb_conversion);
                    if (format == VideoCore::Surface::PixelFormat::Invalid) {
                        admit_reason = "format_invalid";
                        return NativeComputeReject(__LINE__);
                    }
                    const VideoCommon::ImageInfo info{view_tic};
                    if (info.format == VideoCore::Surface::PixelFormat::Invalid ||
                        !info.resources.levels || !info.resources.layers) {
                        admit_reason = "info_invalid";
                        return NativeComputeReject(__LINE__);
                    }
                    // A descriptor can still exceed the u32 processable byte
                    // domain even with saturated size helpers.
                    // First establish an exact (linear/buffer/layered) or
                    // conservative minimum (single-layer tiled) byte bound
                    // in u64, before any 32-bit size arithmetic.
                    const u64 block_bytes = VideoCore::Surface::BytesPerBlock(info.format);
                    const u64 block_height = VideoCore::Surface::DefaultBlockHeight(info.format);
                    const u64 block_width = VideoCore::Surface::DefaultBlockWidth(info.format);
                    if (!block_bytes || !block_width || !block_height) {
                        admit_reason = "block_size";
                        return NativeComputeReject(__LINE__);
                    }
                    u64 minimum_bytes{};
                    if (info.type == VideoCommon::ImageType::Buffer) {
                        if (!Shader::Ampere::NativeQmdWithinByteBudget(
                                info.size.width, 1, 1, 1, block_bytes)) {
                            admit_reason = "buffer_budget";
                            return NativeComputeReject(__LINE__);
                        }
                        minimum_bytes = u64{info.size.width} * block_bytes;
                    } else if (info.type == VideoCommon::ImageType::Linear) {
                        const u64 rows = (u64{info.size.height} + block_height - 1) / block_height;
                        if (!Shader::Ampere::NativeQmdWithinByteBudget(
                                info.pitch, rows, 1, 1, 1)) {
                            admit_reason = "linear_budget";
                            return NativeComputeReject(__LINE__);
                        }
                        minimum_bytes = u64{info.pitch} * rows;
                    } else {
                        // Tiled mipmaps accumulate multiple GOB-aligned levels
                        // in legacy u32 arithmetic. Prove a full-chain u64
                        // lower bound BEFORE trusting that computed size.
                        u64 tiled_minimum{};
                        if (!Shader::Ampere::NativeQmdMipChainMinimumBytes(
                                info.size.width, info.size.height, info.size.depth,
                                info.resources.layers, info.resources.levels,
                                block_width, block_height, block_bytes, tiled_minimum)) {
                            admit_reason = "mipchain_minimum";
                            return NativeComputeReject(__LINE__);
                        }
                        if (info.resources.layers > 1) {
                            if (!Shader::Ampere::NativeQmdWithinByteBudget(
                                    info.layer_stride, info.resources.layers, 1, 1, 1)) {
                                admit_reason = "layer_budget";
                                return NativeComputeReject(__LINE__);
                            }
                            minimum_bytes = u64{info.layer_stride} * info.resources.layers;
                            if (minimum_bytes < tiled_minimum) {
                                admit_reason = "layer_minimum";
                                return NativeComputeReject(__LINE__);
                            }
                        } else {
                            minimum_bytes = tiled_minimum;
                        }
                    }
                    const u64 layer_offset =
                        u64{view_tic.BaseLayer()} * info.layer_stride;
                    // CreateImageView still computes this offset in u32;
                    // never allow its implicit narrowing to point to a
                    // different layer or image allocation on 49-bit NS2.
                    constexpr u64 u32_limit = ~u32{0};
                    if (layer_offset > u32_limit ||
                        view_tic.Address() < layer_offset ||
                        (info.resources.layers > 1 &&
                         u64{info.layer_stride} * info.resources.layers > u32_limit)) {
                        admit_reason = "layer_range";
                        return NativeComputeReject(__LINE__);
                    }
                    const u64 image_base = view_tic.Address() - layer_offset;
                    const u64 bytes = VideoCommon::CalculateGuestSizeInBytes(info);
                    if (!bytes || bytes < minimum_bytes ||
                        bytes > Shader::Ampere::kNativeQmdMaxContiguousBytes) {
                        admit_reason = "guest_size";
                        return NativeComputeReject(__LINE__);
                    }
                    const auto map_image_page = [this](u64 address) {
                        return gpu_memory->GpuToCpuAddress(address);
                    };
                    const bool contiguous = contiguous_spans.Validate(
                        image_base, bytes, map_image_page);
                    if (contiguous) return true;
                    const bool mapped = contiguous_spans.ValidateMapped(
                        image_base, bytes, map_image_page);
                    if (!mapped) admit_reason = "gmmu_span";
                    return mapped;
                }, &admit_diag);
            if (!descriptors) {
#ifdef PS5_NATIVE
                static std::atomic<u32> admit_rejects{};
                char detail[512];
                std::snprintf(detail, sizeof(detail),
                    "program=%016llx check=%s index=%u records=%u handles=%zu "
                    "layout=%s sampler=%s admit=%s raw=0x%08x "
                    "tic=%02x/%u/%u/%u/%u/%u/%u/%ux%ux%u base=%u mips=%u msaa=%u srgb=%u "
                    "tsc=%u/%u/%u/%u/%u/%u",
                    static_cast<unsigned long long>(launch.program_address),
                    admit_diag.check, admit_diag.index, admit_diag.records,
                    resources->image_handles.size(), admit_diag.layout,
                    admit_diag.sampler, admit_reason, admit_diag.raw_handle,
                    admit_diag.tic_header, admit_diag.tic_type,
                    admit_diag.tic_format, admit_diag.tic_r,
                    admit_diag.tic_g, admit_diag.tic_b, admit_diag.tic_a,
                    admit_diag.tic_width, admit_diag.tic_height,
                    admit_diag.tic_depth, admit_diag.tic_base,
                    admit_diag.tic_mips, admit_diag.tic_msaa,
                    admit_diag.tic_srgb, admit_diag.tsc_wrap,
                    admit_diag.tsc_filter, admit_diag.tsc_reduction,
                    admit_diag.tsc_min_lod, admit_diag.tsc_max_lod,
                    admit_diag.tsc_srgb);
                NativeComputeDiag(admit_rejects,
                                  "EDEN_NS2_COMPUTE_ADMIT_REJECT", detail);
#endif
                return NativeComputeReject(__LINE__);
            }
            if (!registry.IsComputeCurrent(kepler_compute, *ticket)) {
#ifdef PS5_NATIVE
                NativeComputeFinalDiag(launch.program_address, "admit",
                                       "registry_current", 1, 0);
#endif
                return NativeComputeReject(__LINE__);
            }
            // A captured array of raw u32s is not yet a cache descriptor.
            // Decode the real TICEntry/TSCEntry ABI with no slot allocation.
            // The second guest-table read below still authenticates these
            // exact bytes under the current TextureCache channel lock.
            Shader::Ampere::NativeQmdDecodeDiagnostic decode_diag{};
            const auto typed_descriptors = tables.DecodeAdmitted(
                *resources, *descriptors, &decode_diag);
            Shader::Ampere::NativeQmdTypedLayoutDiagnostic typed_diag{};
            const bool typed_ok = typed_descriptors.has_value();
            bool layout_ok = false;
            if (typed_ok) {
                layout_ok = Shader::Ampere::NativeQmdTypedImageLayoutMatches(
                    *compiled.info, *typed_descriptors, true);
                if (!layout_ok) {
                    (void)Shader::Ampere::NativeQmdTypedImageLayoutFirstMismatch(
                        *compiled.info, *typed_descriptors, true, typed_diag);
                }
            }
            const bool image_current =
                registry.IsComputeCurrent(kepler_compute, *ticket);
            if (!typed_ok || !layout_ok || !image_current) {
#ifdef PS5_NATIVE
                static std::atomic<u32> image_rejects{};
                const auto n =
                    image_rejects.fetch_add(1, std::memory_order_relaxed) + 1;
                if (n <= 16 || (n & (n - 1)) == 0) {
                    std::fprintf(stderr,
                        "EDEN_NS2_COMPUTE_IMAGE_REJECT count=%u program=%016llx "
                        "typed=%u layout=%u current=%u check=%s index=%u kind=%u "
                        "rec_kind=%u desc_type=%u desc_fmt=%u desc_int=%u "
                        "desc_wr=%u desc_msaa=%u desc_ba=%u desc_count=%u "
                        "tic_fmt=%u tic_type=%u tic_r=%u tic_g=%u tic_b=%u "
                        "tic_a=%u tic_msaa=%u tic_srgb=%u tic_norm=%u "
                        "tic_size=%ux%ux%u typed_size=%u dec_check=%s "
                        "dec_idx=%u dec_recs=%u dec_hdr=%u dec_fmt=%u "
                        "dec_r=%u dec_g=%u dec_b=%u dec_a=%u "
                        "dec_dim=%ux%ux%u dec_base=%u dec_mips=%u "
                        "dec_msaa=%u dec_srgb=%u dec_wrap=%u dec_filt=%u "
                        "dec_red=%u dec_lod=%u/%u dec_tsc_srgb=%u "
                        "cbuf=%u cbuf_off=%u shift=%u mask=%08x size_shift=%u "
                        "lit=%08x hprog=%u secondary=%u sec_cbuf=%u "
                        "sec_off=%u sec_shift=%u sec_mask=%08x tic_idx=%u "
                        "tsc_idx=%u tic_addr=%016llx\n",
                        n, static_cast<unsigned long long>(launch.program_address),
                        typed_ok ? 1U : 0U, layout_ok ? 1U : 0U,
                        image_current ? 1U : 0U, typed_diag.check,
                        typed_diag.index, typed_diag.kind,
                        typed_diag.record_kind, typed_diag.desc_type,
                        typed_diag.desc_format, typed_diag.desc_integer,
                        typed_diag.desc_written, typed_diag.desc_msaa,
                        typed_diag.desc_byte_addressed, typed_diag.desc_count,
                        typed_diag.tic_format, typed_diag.tic_type,
                        typed_diag.tic_r, typed_diag.tic_g, typed_diag.tic_b,
                        typed_diag.tic_a, typed_diag.tic_msaa,
                        typed_diag.tic_srgb, typed_diag.tic_norm,
                        typed_diag.tic_width, typed_diag.tic_height,
                        typed_diag.tic_depth, typed_diag.typed_size,
                        decode_diag.check, decode_diag.index,
                        decode_diag.records, decode_diag.tic_header,
                        decode_diag.tic_format, decode_diag.tic_r,
                        decode_diag.tic_g, decode_diag.tic_b,
                        decode_diag.tic_a, decode_diag.tic_width,
                        decode_diag.tic_height, decode_diag.tic_depth,
                        decode_diag.tic_base, decode_diag.tic_mips,
                        decode_diag.tic_msaa, decode_diag.tic_srgb,
                        decode_diag.tsc_wrap, decode_diag.tsc_filter,
                        decode_diag.tsc_reduction, decode_diag.tsc_min_lod,
                        decode_diag.tsc_max_lod, decode_diag.tsc_srgb,
                        typed_diag.desc_cbuf_index,
                        typed_diag.desc_cbuf_offset,
                        typed_diag.desc_shift_left,
                        typed_diag.desc_primary_mask,
                        typed_diag.desc_size_shift,
                        typed_diag.desc_literal_bits,
                        typed_diag.desc_handle_program,
                        typed_diag.desc_has_secondary,
                        typed_diag.desc_secondary_cbuf_index,
                        typed_diag.desc_secondary_cbuf_offset,
                        typed_diag.desc_secondary_shift_left,
                        typed_diag.desc_secondary_mask,
                        typed_diag.tic_index, typed_diag.tsc_index,
                        static_cast<unsigned long long>(typed_diag.tic_address));
                }
#endif
                return NativeComputeReject(__LINE__);
            }
            // The native process ticket alone is insufficient: the shared
            // TextureCache may currently belong to another Maxwell/Ampere
            // GPU channel or address space. Check the exact cache owner
            // under its existing mutex; never bind a view from another GMMU.
            // Registry epoch check remains OUTSIDE this lock to avoid a
            // potential registry->texture lock inversion on channel teardown.
            bool same_cache_channel{};
            {
                std::scoped_lock lock{texture_cache.mutex};
                // A reentrant GMMU read can flush this same image cache.
                // Keep ownership until ALL TIC/TSC checks and leases finish.
                NativeTextureReadLockScope native_texture_read_scope{this};
                same_cache_channel = texture_cache.NativeChannelMatches(
                    *kepler_compute, *gpu_memory);
                // The engine epoch can stay valid while guest code rewrites
                // TIC/TSC base/limit registers. Never authenticate bytes from
                // an OLD table and bind them as the currently active one.
                if (same_cache_channel) {
                    const auto& live_regs = kepler_compute->regs;
                    same_cache_channel = tables.SameRegisters(
                        live_regs.tic.Address(), live_regs.tic.limit,
                        live_regs.tsc.Address(), live_regs.tsc.limit,
                        launch.linked_tsc);
                }
                // TIC/TSC can be rewritten while the shader is compiled.
                // Recheck the captured table while the cache's selected
                // engine/space is stable, before a future binding path is
                // permitted to acquire or publish any cache slot.
                if (same_cache_channel) {
                    same_cache_channel = tables.MatchesSnapshot(
                        *resources, *descriptors,
                        [this](u64 address, void* bytes, std::size_t size) {
                            return VideoCommon::ReadNs2GpuShader(
                                gpu_memory, address, bytes, size);
                        });
                }
                // A 1D buffer TIC is owned by BufferCache; TextureCache
                // resolves its typed view metadata, not a fake VkImageView.
                // Decode under the same channel mutex used for 2D images.
                if (same_cache_channel) {
                    native_images.reserve(typed_descriptors->size());
                    native_texels.reserve(typed_descriptors->size());
                    size_t position{};
#ifdef PS5_NATIVE
                    static std::atomic<u32> bind_rejects{};
                    const auto log_bind_reject = [&](
                        const char* stage, const char* reason,
                        const Shader::Ampere::NativeQmdTypedTextureRecord* item,
                        u64 id) {
                        char detail[384];
                        if (item) {
                            const auto& tic = item->tic;
                            std::snprintf(detail, sizeof(detail),
                                "program=%016llx stage=%s reason=%s id=%llu kind=%u "
                                "tic_idx=%u tsc_idx=%u written=%u "
                                "tic=%02x/%u/%u/%u/%u/%u/%u/%ux%ux%u base=%u mips=%u msaa=%u srgb=%u",
                                static_cast<unsigned long long>(launch.program_address),
                                stage, reason, static_cast<unsigned long long>(id),
                                static_cast<u32>(item->kind), item->tic_index,
                                item->tsc_index,
                                item->is_written ? 1U : 0U,
                                static_cast<u32>(tic.header_version.Value()),
                                static_cast<u32>(tic.texture_type.Value()),
                                static_cast<u32>(tic.format.Value()),
                                static_cast<u32>(tic.r_type.Value()),
                                static_cast<u32>(tic.g_type.Value()),
                                static_cast<u32>(tic.b_type.Value()),
                                static_cast<u32>(tic.a_type.Value()),
                                tic.Width(), tic.Height(), tic.Depth(),
                                static_cast<u32>(tic.BaseLayer()),
                                static_cast<u32>(tic.res_min_mip_level.Value()) |
                                    (static_cast<u32>(tic.res_max_mip_level.Value()) << 4) |
                                    (static_cast<u32>(tic.max_mip_level.Value()) << 8),
                                static_cast<u32>(tic.msaa_mode.Value()),
                                static_cast<u32>(tic.srgb_conversion.Value()));
                        } else {
                            std::snprintf(detail, sizeof(detail),
                                "program=%016llx stage=%s reason=%s id=%llu",
                                static_cast<unsigned long long>(launch.program_address),
                                stage, reason, static_cast<unsigned long long>(id));
                        }
                        NativeComputeDiag(bind_rejects,
                                          "EDEN_NS2_COMPUTE_BIND_REJECT", detail);
                    };
#else
                    const auto log_bind_reject = [](const char*, const char*,
                        const Shader::Ampere::NativeQmdTypedTextureRecord*, u64) {};
#endif
                    const auto bind_texel = [&](const Shader::Ampere::NativeQmdTypedTextureRecord& item,
                                                Shader::Ampere::NativeQmdImageKind kind,
                                                bool written) {
                        if (item.kind != kind || item.is_written != written ||
                            !item.tic.IsBuffer()) {
                            log_bind_reject("texel", "record", &item, 0);
                            return NativeComputeReject(__LINE__);
                        }
                        const auto id = texture_cache.AcquireNativeImageView(
                            *kepler_compute, *gpu_memory, item.tic);
                        if (id == VideoCommon::NULL_IMAGE_VIEW_ID) {
                            log_bind_reject("texel", "acquire", &item, id.index);
                            return NativeComputeReject(__LINE__);
                        }
                        const auto& view = texture_cache.GetImageView(id);
                        if (!view.IsBuffer() || !view.GpuAddr() ||
                            !view.BufferSize() ||
                            view.format == VideoCore::Surface::PixelFormat::Invalid) {
                            log_bind_reject("texel", "view", &item, id.index);
                            return NativeComputeReject(__LINE__);
                        }
                        u64 cpu{};
                        if (!contiguous_spans.Validate(
                                view.GpuAddr(), view.BufferSize(),
                                [this](u64 page) {
                                    return gpu_memory->GpuToCpuAddress(page);
                                }, &cpu)) {
                            log_bind_reject("texel", "span", &item, id.index);
                            return NativeComputeReject(__LINE__);
                        }
                        native_texels.push_back({
                            .guest_gpu_address = view.GpuAddr(),
                            .guest_cpu_address = cpu,
                            .guest_bytes = view.BufferSize(),
                            .format = view.format,
                            .storage = kind == Shader::Ampere::NativeQmdImageKind::ImageBuffer,
                            .is_written = written,
                        });
                        return true;
                    };
                    for (const auto& reflection : compiled.info->texture_buffer_descriptors) {
                        for (u32 index = 0; index < reflection.count; ++index) {
                            if (position >= typed_descriptors->size() ||
                                !bind_texel((*typed_descriptors)[position++],
                                    Shader::Ampere::NativeQmdImageKind::TextureBuffer,
                                    false)) {
                                same_cache_channel = false;
                                break;
                            }
                        }
                        if (!same_cache_channel) break;
                    }
                    if (same_cache_channel) {
                        for (const auto& reflection : compiled.info->image_buffer_descriptors) {
                            for (u32 index = 0; index < reflection.count; ++index) {
                                if (position >= typed_descriptors->size() ||
                                    !bind_texel((*typed_descriptors)[position++],
                                        Shader::Ampere::NativeQmdImageKind::ImageBuffer,
                                        reflection.is_written)) {
                                    same_cache_channel = false;
                                    break;
                                }
                            }
                            if (!same_cache_channel) break;
                        }
                    }
                    const auto bind = [&](const Shader::Ampere::NativeQmdTypedTextureRecord& item,
                                          Shader::TextureType type, bool storage,
                                          Shader::ImageFormat format, bool depth, bool written,
                                          bool byte_addressed = false) {
                        if (item.kind != (storage
                                ? Shader::Ampere::NativeQmdImageKind::StorageImage
                                : Shader::Ampere::NativeQmdImageKind::SampledTexture) ||
                            item.is_written != written) {
                            log_bind_reject("image", "record", &item, 0);
                            return NativeComputeReject(__LINE__);
                        }
                        if (Shader::Ampere::NativeQmdTicIsNull(item.tic)) {
                            // Zero-address TIC: bind the shared Vulkan null
                            // image descriptor and permanent null sampler.
                            // No TextureCache image, GMMU span or pin exists.
                            auto& null_view = texture_cache.GetImageView(
                                VideoCommon::NULL_IMAGE_VIEW_ID);
                            NativeComputeImageBinding native{};
                            native.view = storage
                                ? null_view.StorageView(type, format, byte_addressed)
                                : null_view.Handle(type);
                            native.storage = storage;
                            native.is_written = written;
                            native.null_image = true;
                            native.cache_view = VideoCommon::NULL_IMAGE_VIEW_ID;
                            if (!storage) {
                                auto& null_sampler = texture_cache.GetSampler(
                                    VideoCommon::NULL_SAMPLER_ID);
                                native.sampler = null_sampler.HandleFor(null_view, depth);
                                if (native.sampler == VK_NULL_HANDLE) {
                                    log_bind_reject("image", "null_sampler", &item, 0);
                                    return NativeComputeReject(__LINE__);
                                }
                            }
                            native_images.push_back(std::move(native));
                            return true;
                        }
                        const auto id = texture_cache.AcquireNativeImageView(
                            *kepler_compute, *gpu_memory, item.tic);
                        if (id == VideoCommon::NULL_IMAGE_VIEW_ID) {
                            log_bind_reject("image", "acquire", &item, id.index);
                            return NativeComputeReject(__LINE__);
                        }
                        const auto pinned = texture_cache.PinNativeImageView(id);
                        if (!pinned) {
                            log_bind_reject("image", "pin", &item, id.index);
                            return NativeComputeReject(__LINE__);
                        }
                        auto& view = texture_cache.GetImageView(id);
                        if (view.ImageHandle() == VK_NULL_HANDLE) {
                            log_bind_reject("image", "image_handle", &item, id.index);
                            return NativeComputeReject(__LINE__);
                        }
                        // The TIC payload was mapped when its VkImageView
                        // was acquired. Record the backing physical address
                        // so a same-bytes GMMU remap during Vulkan staging
                        // cannot publish the stale image at vkCmdDispatch.
                        const auto pinned_tic = VideoCommon::TextureViewHeader(
                            item.tic, gpu_memory->UsesNativeTiling());
                        const VideoCommon::ImageInfo pinned_info{pinned_tic};
                        const u64 layer_offset =
                            u64{pinned_tic.BaseLayer()} * pinned_info.layer_stride;
                        if (pinned_tic.Address() < layer_offset) {
                            log_bind_reject("image", "layer_range", &item, id.index);
                            return NativeComputeReject(__LINE__);
                        }
                        const u64 guest_base = pinned_tic.Address() - layer_offset;
                        const u64 guest_bytes =
                            VideoCommon::CalculateGuestSizeInBytes(pinned_info);
                        u64 guest_cpu_base{};
                        const auto map_image_page = [this](u64 page) {
                            return gpu_memory->GpuToCpuAddress(page);
                        };
                        bool noncontiguous = false;
                        bool span_ok = contiguous_spans.Validate(
                            guest_base, guest_bytes, map_image_page, &guest_cpu_base);
                        if (!span_ok) {
                            span_ok = contiguous_spans.ValidateMapped(
                                guest_base, guest_bytes, map_image_page, &guest_cpu_base);
                            noncontiguous = span_ok;
                        }
                        if (!guest_bytes || !span_ok) {
                            log_bind_reject("image", "guest_size", &item, id.index);
                            return NativeComputeReject(__LINE__);
                        }
                        VkImageView handle{};
                        if (storage && byte_addressed &&
                            item.tic.format.Value() == Tegra::Texture::TextureFormat::R16) {
                            const auto* original = NativePackedR16Backing(view, device);
                            if (packed_r16 || noncontiguous || resources->uses_global_memory ||
                                !original || original->gpu_addr != guest_base ||
                                original->cpu_addr != guest_cpu_base ||
                                original->guest_size_bytes != guest_bytes) {
                                log_bind_reject("image", "packed_r16", &item, id.index);
                                return NativeComputeReject(__LINE__);
                            }
                            packed_r16 = CreateNativePackedR16(view, id, *original, device,
                                                               memory_allocator);
                            handle = *packed_r16->view;
                        } else {
                            handle = storage ? view.StorageView(type, format, byte_addressed)
                                             : view.Handle(type);
                        }
                        if (handle == VK_NULL_HANDLE) {
                            log_bind_reject("image", "view_handle", &item, id.index);
                            return NativeComputeReject(__LINE__);
                        }
                        NativeComputeImageBinding native{};
                        native.view = handle;
                        native.storage = storage;
                        native.is_written = written;
                        native.cache_view = id;
                        native.guest_gpu_address = guest_base;
                        native.guest_cpu_address = guest_cpu_base;
                        native.guest_bytes = guest_bytes;
                        native.guest_noncontiguous = noncontiguous;
                        native.image_pin = pinned->backing_image;
                        native.view_pin = pinned->image_view;
                        if (!storage) {
                            if (!item.sampler) {
                                log_bind_reject("image", "sampler_missing", &item, id.index);
                                return NativeComputeReject(__LINE__);
                            }
                            const auto sid = texture_cache.AcquireNativeSampler(
                                *kepler_compute, *gpu_memory, *item.sampler);
                            native.sampler_pin = texture_cache.PinNativeSampler(sid);
                            if (!native.sampler_pin) {
                                log_bind_reject("image", "sampler_pin", &item, id.index);
                                return NativeComputeReject(__LINE__);
                            }
                            native.sampler = texture_cache.GetSampler(sid).HandleFor(view, depth);
                            if (native.sampler == VK_NULL_HANDLE) {
                                log_bind_reject("image", "sampler_handle", &item, id.index);
                                return NativeComputeReject(__LINE__);
                            }
                        }
                        native_images.push_back(std::move(native));
                        return true;
                    };
                    for (const auto& reflection : compiled.info->texture_descriptors) {
                        for (u32 index = 0; index < reflection.count; ++index) {
                            if (position >= typed_descriptors->size() ||
                                !bind((*typed_descriptors)[position++],
                                      reflection.type, false, Shader::ImageFormat{},
                                      reflection.is_depth, false)) {
                                same_cache_channel = false;
                                break;
                            }
                        }
                        if (!same_cache_channel) break;
                    }
                    if (same_cache_channel) {
                        for (const auto& reflection : compiled.info->image_descriptors) {
                            for (u32 index = 0; index < reflection.count; ++index) {
                                if (position >= typed_descriptors->size() ||
                                    !bind((*typed_descriptors)[position++],
                                          reflection.type, true, reflection.format,
                                          false, reflection.is_written, reflection.is_byte_addressed)) {
                                    same_cache_channel = false;
                                    break;
                                }
                            }
                            if (!same_cache_channel) break;
                        }
                    }
                    if (same_cache_channel) {
                        // The selected cache channel can change between the
                        // individual view and sampler acquisitions, since
                        // they each release config_mutex. Check the exact
                        // engine/GMMU AND current TIC/TSC registers again
                        // while the outer texture mutex is still held.
                        const auto& live_regs = kepler_compute->regs;
                        const bool pos_ok =
                            position == typed_descriptors->size();
                        const bool channel_ok = pos_ok &&
                            texture_cache.NativeChannelMatches(
                                *kepler_compute, *gpu_memory);
                        const bool regs_ok = channel_ok &&
                            tables.SameRegisters(
                                live_regs.tic.Address(), live_regs.tic.limit,
                                live_regs.tsc.Address(), live_regs.tsc.limit,
                                launch.linked_tsc);
                        const bool snapshot_ok = regs_ok &&
                            tables.MatchesSnapshot(
                                *resources, *descriptors,
                                [this](u64 address, void* bytes, std::size_t size) {
                                    return VideoCommon::ReadNs2GpuShader(
                                        gpu_memory, address, bytes, size);
                                });
                        same_cache_channel =
                            pos_ok && channel_ok && regs_ok && snapshot_ok;
                        if (!same_cache_channel) {
                            log_bind_reject("final", "recheck", nullptr, 0);
#ifdef PS5_NATIVE
                            NativeComputeFinalDiag(launch.program_address, "bind",
                                "final_recheck",
                                (static_cast<u64>(pos_ok) << 0) |
                                    (static_cast<u64>(channel_ok) << 1) |
                                    (static_cast<u64>(regs_ok) << 2) |
                                    (static_cast<u64>(snapshot_ok) << 3),
                                (static_cast<u64>(position) << 32) |
                                    static_cast<u32>(typed_descriptors->size()));
#endif
                        }
                    }
                }
            }
            if (!same_cache_channel ||
                !registry.IsComputeCurrent(kepler_compute, *ticket)) {
#ifdef PS5_NATIVE
                NativeComputeFinalDiag(launch.program_address, "image",
                    same_cache_channel ? "registry_current" : "channel",
                    static_cast<u64>(native_images.size()),
                    static_cast<u64>(native_texels.size()));
#endif
                return NativeComputeReject(__LINE__);
            }
            if (native_images.size() + native_texels.size() !=
                typed_descriptors->size()) {
#ifdef PS5_NATIVE
                NativeComputeFinalDiag(launch.program_address, "image",
                    "typed_count",
                    static_cast<u64>(native_images.size() + native_texels.size()),
                    static_cast<u64>(typed_descriptors->size()));
#endif
                return NativeComputeReject(__LINE__);
            }
            // Move, do not re-read or approximate the original table: these
            // exact records must still match just before vkCmdDispatch.
            staged_image_tables = tables;
            staged_image_records = std::move(*descriptors);
        }
        if (!(native_images.empty() && native_texels.empty()
                  ? resources->HasResolvedBufferBindings()
                  : resources->HasResolvedGpuBufferBindings())) {
#ifdef PS5_NATIVE
            static std::atomic<u32> bindmap_rejects{};
            char detail[320];
            std::snprintf(detail, sizeof(detail),
                "program=%016llx images=%zu texels=%zu tic=%u mem=%u global=%u "
                "resolved=%u nullmask=%016llx uniform=%zu storage=%zu",
                static_cast<unsigned long long>(launch.program_address),
                native_images.size(), native_texels.size(),
                resources->requires_tic_tsc ? 1U : 0U,
                resources->requires_memory_layout ? 1U : 0U,
                resources->uses_global_memory ? 1U : 0U,
                resources->global_layout_resolved ? 1U : 0U,
                static_cast<unsigned long long>(resources->null_storage_allowed),
                resources->uniform_buffers.size(),
                resources->storage_buffers.size());
            NativeComputeDiag(bindmap_rejects,
                              "EDEN_NS2_COMPUTE_BINDMAP_REJECT", detail);
#endif
            return NativeComputeReject(__LINE__);
        }

        const auto bytes = compiled.words.size() * sizeof(u32);
        const u64 shader_hash = Common::CityHash64(
            reinterpret_cast<const char*>(compiled.words.data()), bytes) | u64{1};
        auto owned = pipeline_cache.CreateNativeComputePipeline(compiled, shader_hash);
        if (!owned || !registry.IsComputeCurrent(kepler_compute, *ticket)) {
#ifdef PS5_NATIVE
            NativeComputeFinalDiag(launch.program_address, "pipeline",
                owned ? "registry_current" : "create_failed",
                static_cast<u64>(native_images.size()),
                static_cast<u64>(native_texels.size()));
#endif
            return NativeComputeReject(__LINE__);
        }
        std::shared_ptr<ComputePipeline> pipeline{std::move(owned)};
        struct NativeComputePinnedLifetime {
            std::shared_ptr<ComputePipeline> pipeline;
            std::vector<NativeComputeImageBinding> images;
            std::shared_ptr<NativePackedR16> packed_r16;
        };
        std::shared_ptr<NativeComputePinnedLifetime> pinned_lifetime;
        if (!native_images.empty()) {
            pinned_lifetime = std::make_shared<NativeComputePinnedLifetime>();
            pinned_lifetime->pipeline = pipeline;
            pinned_lifetime->images = std::move(native_images);
            pinned_lifetime->packed_r16 = packed_r16;
        }
        // ConfigureNative and Scheduler::Record can throw AFTER recording
        // closures that capture ComputePipeline*. A normal return-false or
        // exception must not release that owner before its GPU timeline.
        // The scope guard is armed only after descriptor staging can start.
        bool native_recording_started = false;
        auto native_compute_retirement = SCOPE_GUARD {
            if (!native_recording_started || !pipeline) return;
            try {
                if (pinned_lifetime)
                    Shader::Ampere::RetainNativeComputeUntilGpuTick(
                        scheduler, fence_manager, pinned_lifetime);
                else
                    Shader::Ampere::RetainNativeComputeUntilGpuTick(
                        scheduler, fence_manager, pipeline);
            } catch (...) {
                // The retention helper already waits a submitted tick on
                // callback-registration failure. Keep this final emergency
                // drain noexcept while unwinding another exception.
                try { scheduler.Finish(); } catch (...) {}
            }
        };
        // The native owner must survive GPU completion independently of
        // immediate guest callbacks. Use the host-tested timeline helper.
        // ConfigureNative takes BufferCache::mutex. The descriptor queue
        // and ring can synchronously wait for GPU work, so perform the same
        // preflight used by Switch 1 BEFORE acquiring that cache mutex.
        // No native descriptor is published until the epoch is rechecked.
        const auto preflight_guest = [&] {
            return pipeline->HasDescriptorEntries() &&
                guest_descriptor_queue.PreflightExactGuestDraw(
                    [this] { scheduler.WaitWorker(); },
                    pipeline->DescriptorEntryReservation());
        };
        if (preflight_guest())
            gpu_memory->FlushCaching();
        if (pipeline->CanUseDescriptorBuffer() &&
            descriptor_buffer_ring.PreflightFrameReuse(scheduler)) {
            gpu_memory->FlushCaching();
            if (preflight_guest())
                gpu_memory->FlushCaching();
        }
        if (descriptor_buffer_ring.PreflightCapacity(
                scheduler, pipeline->DescriptorRingPreflightSize())) {
            gpu_memory->FlushCaching();
            if (preflight_guest())
                gpu_memory->FlushCaching();
        }
        pipeline->PreflightDescriptorScratch();
        if (!registry.IsComputeCurrent(kepler_compute, *ticket)) {
#ifdef PS5_NATIVE
            NativeComputeFinalDiag(launch.program_address, "preflight",
                "registry_current", 0, 0);
#endif
            return NativeComputeReject(__LINE__);
        }
        // The original QMD resource plan was read before shader compilation.
        // CBUF descriptors are mutable even when both GPU address ranges
        // remain mapped. Refuse stale/aliased captures before staging Vulkan.
        const auto before_binding = resource_owner->BuildResourcePlan(*compiled.info);
        if (!before_binding || !resources->SameBufferBindings(*before_binding) ||
            !registry.IsComputeCurrent(kepler_compute, *ticket)) {
#ifdef PS5_NATIVE
            NativeComputeFinalDiag(launch.program_address, "before_binding",
                !before_binding ? "build" :
                    (!resources->SameBufferBindings(*before_binding) ? "changed"
                                                                    : "registry_current"),
                static_cast<u64>(native_images.size()),
                static_cast<u64>(native_texels.size()));
#endif
            return NativeComputeReject(__LINE__);
        }
        // Match every actual BufferCache allocation to its physical GMMU
        // backing before descriptor staging. QMD bytes and GPU addresses
        // alone cannot detect same-address guest remapping.
        Shader::Ampere::NativeQmdPhysicalBufferSnapshot staged_buffer_mappings{};
        if (!staged_buffer_mappings.Capture(
                *resources, [this](u64 address) {
                    return gpu_memory->GpuToCpuAddress(address);
                }, &contiguous_spans)) {
#ifdef PS5_NATIVE
            NativeComputeFinalDiag(launch.program_address, "snapshot",
                "capture", static_cast<u64>(resources->uniform_buffers.size()),
                static_cast<u64>(resources->storage_buffers.size()));
#endif
            return NativeComputeReject(__LINE__);
        }
        scheduler.RequestOutsideRenderPassOperationContext();
        native_recording_started = true;
        std::vector<NativeComputeBufferBinding> staged_native_buffers;
        {
            std::scoped_lock lock{buffer_cache.mutex};
            const std::span<const NativeComputeImageBinding> bindings =
                pinned_lifetime
                    ? std::span<const NativeComputeImageBinding>{pinned_lifetime->images}
                    : std::span<const NativeComputeImageBinding>{};
            if (!pipeline->ConfigureNative(
                    *resources, *gpu_memory, scheduler, buffer_cache,
                    bindings, native_texels, staged_native_buffers,
                    &contiguous_spans)) {
#ifdef PS5_NATIVE
                NativeComputeFinalDiag(launch.program_address, "configure",
                    "reject", static_cast<u64>(bindings.size()),
                    static_cast<u64>(native_texels.size()));
#endif
                return NativeComputeReject(__LINE__);
            }
        }
        // ConfigureNative may have recorded descriptor closures already.
        // Validate CBUF bytes one final time after staging; an inconsistent
        // dispatch must retain its Vulkan owner until those commands retire.
        bool current_after_staging = false;
        [[maybe_unused]] u32 final_detail = 0;
        try {
            const auto after_binding = resource_owner->BuildResourcePlan(*compiled.info);
            current_after_staging = after_binding &&
                resources->SameBufferBindings(*after_binding);
            if (!current_after_staging) final_detail = after_binding ? 2 : 1;
        } catch (...) {
            final_detail = 3;
            // A guest CBUF may become unmapped while re-reading it. A failed
            // read is a refused dispatch, never early pipeline destruction.
        }
        // A guest can remap CBUF/SSBO physical backing without altering
        // the QMD descriptor bytes. Refuse the old Vulkan buffers BEFORE
        // any native GPU-dirty write publication or vkCmdDispatch enqueue.
        if (current_after_staging) {
            current_after_staging = staged_buffer_mappings.Matches(
                *resources, [this](u64 address) {
                    return gpu_memory->GpuToCpuAddress(address);
                }, &contiguous_spans);
            if (!current_after_staging) final_detail = 4;
        }
        // A guest can rewrite TIC/TSC after the shared TextureCache pinned
        // the original view and while BufferCache stages its descriptors.
        // The CBUF reread above cannot detect that race. Re-authenticate
        // complete raw TIC/TSC records and channel identity once more AFTER
        // staging, before any compute Dispatch is recorded. The outer
        // texture mutex also preserves the scoped reentrant readback lease.
        if (current_after_staging && staged_image_tables && staged_image_records) {
            std::scoped_lock lock{texture_cache.mutex};
            NativeTextureReadLockScope native_texture_read_scope{this};
            const auto& live_regs = kepler_compute->regs;
            const bool image_channel = texture_cache.NativeChannelMatches(
                *kepler_compute, *gpu_memory);
            const bool image_regs = image_channel &&
                staged_image_tables->SameRegisters(
                    live_regs.tic.Address(), live_regs.tic.limit,
                    live_regs.tsc.Address(), live_regs.tsc.limit,
                    launch.linked_tsc);
            const bool image_snapshot = image_regs &&
                staged_image_tables->MatchesSnapshot(
                    *resources, *staged_image_records,
                    [this](u64 address, void* bytes, std::size_t size) {
                        return VideoCommon::ReadNs2GpuShader(
                            gpu_memory, address, bytes, size);
                    });
            current_after_staging =
                image_channel && image_regs && image_snapshot;
            if (!current_after_staging)
                final_detail = image_channel ? (image_regs ? 7 : 6) : 5;
            // Unchanged raw TIC/TSC words do not prove unchanged physical
            // image contents. Recheck the full 4-KiB GMMU span and exact
            // original CPU backing of every fence-owned VkImage before
            // publishing any writable guest buffer side effects.
            if (current_after_staging && pinned_lifetime) {
                for (const auto& image : pinned_lifetime->images) {
                    if (image.null_image) continue;
                    u64 cpu{};
                    const auto map_image_page = [this](u64 page) {
                        return gpu_memory->GpuToCpuAddress(page);
                    };
                    const bool image_span = image.guest_noncontiguous
                        ? contiguous_spans.ValidateMapped(
                              image.guest_gpu_address, image.guest_bytes,
                              map_image_page, &cpu)
                        : contiguous_spans.Validate(
                              image.guest_gpu_address, image.guest_bytes,
                              map_image_page, &cpu);
                    if (!image_span || cpu != image.guest_cpu_address) {
                        current_after_staging = false;
                        final_detail = 8;
                        break;
                    }
                }
            }
        }
        // Texel buffer VkBufferViews live in the shared BufferCache, not
        // pinned VkImageViews. Reject same-VA GMMU remaps after staging.
        // Storage writes are still not marked until ALL views pass.
        if (current_after_staging) {
            for (const auto& texel : native_texels) {
                u64 cpu{};
                if (!contiguous_spans.Validate(
                        texel.guest_gpu_address, texel.guest_bytes,
                        [this](u64 page) {
                            return gpu_memory->GpuToCpuAddress(page);
                        }, &cpu) ||
                    cpu != texel.guest_cpu_address) {
                    current_after_staging = false;
                    final_detail = 9;
                    break;
                }
            }
        }
        // SPIR-V compilation and descriptor staging can outlast a guest
        // code rewrite without changing TIC, TSC or QMD CBUF metadata.
        // Recheck the exact original Ampere words after image admission.
        if (!current_after_staging) {
#ifdef PS5_NATIVE
            NativeComputeFinalDiag(launch.program_address, "post_staging",
                "staging", final_detail, 0);
#endif
            // Scope retirement also handles this rejection; do not release
            // already recorded Vulkan descriptor-bind closures early.
            return NativeComputeReject(__LINE__);
        }
        if (!captured.ComputeSourceMatches(
                launch.program_address, VideoCommon::ReadNs2GpuShader,
                gpu_memory)) {
#ifdef PS5_NATIVE
            NativeComputeFinalDiag(launch.program_address, "post_staging",
                "source", final_detail, 0);
#endif
            return NativeComputeReject(__LINE__);
        }
        if (!registry.IsComputeCurrent(kepler_compute, *ticket)) {
#ifdef PS5_NATIVE
            NativeComputeFinalDiag(launch.program_address, "post_staging",
                "registry_current", final_detail, 0);
#endif
            return NativeComputeReject(__LINE__);
        }

        // Deferred GPU write tracking is a commit, not descriptor staging.
        // Rejecting a QMD because its guest CBUF or TIC/TSC changed must
        // never tag unrelated guest RAM as GPU-written: a later CPU read
        // could otherwise download stale Vulkan storage over newer CPU data.
        // Drop the phase cache so the locked commit below performs exactly
        // ONE fresh full page walk per unique span, then reuses it for
        // packed/disjoint and staged-buffer checks.
        contiguous_spans.Clear();
        std::vector<VideoCommon::ImageId> native_written_images;
        if (pinned_lifetime)
            native_written_images.reserve(pinned_lifetime->images.size());
        std::unique_lock texture_commit_lock{texture_cache.mutex, std::defer_lock};
        std::unique_lock buffer_commit_lock{buffer_cache.mutex, std::defer_lock};
#ifdef PS5_NATIVE
        const auto commit_reject = [&](const char* reason) {
            NativeComputeFinalDiag(launch.program_address, "commit", reason, 0, 0);
            return NativeComputeReject(__LINE__);
        };
#else
        const auto commit_reject = [](const char*) {
            return NativeComputeReject(__LINE__);
        };
#endif
        {
            if (pinned_lifetime)
                std::lock(buffer_commit_lock, texture_commit_lock);
            else
                buffer_commit_lock.lock();
            // A VA can stay mapped while a guest remaps its physical pages.
            // Recheck the exact pre-staging backing here, under the commit
            // lock, not merely contiguous coverage. Matches also validates
            // the full 49-bit span, so no second mapping walk is needed.
            if (!staged_buffer_mappings.Matches(
                    *resources, [this](u64 address) {
                        return gpu_memory->GpuToCpuAddress(address);
                    }, &contiguous_spans))
                return commit_reject("buffer_mappings");
            // Validate the live image/view slots under the same cache locks
            // as writable buffers. A fence pin keeps a retired Vulkan object
            // alive but does NOT make a recycled TextureCache slot its owner.
            if (pinned_lifetime) {
                if (!texture_cache.NativeChannelMatches(*kepler_compute, *gpu_memory))
                    return commit_reject("channel");
                for (const auto& image : pinned_lifetime->images) {
                    if (image.null_image) continue;
                    const auto id = texture_cache.ResolveNativePinnedImage(
                        image.cache_view, image.image_pin, image.view_pin, image.is_written);
                    u64 cpu{};
                    const auto map_image_page = [this](u64 page) {
                        return gpu_memory->GpuToCpuAddress(page);
                    };
                    const bool image_span = image.guest_noncontiguous
                        ? contiguous_spans.ValidateMapped(
                              image.guest_gpu_address, image.guest_bytes,
                              map_image_page, &cpu)
                        : contiguous_spans.Validate(
                              image.guest_gpu_address, image.guest_bytes,
                              map_image_page, &cpu);
                    if (!id || !image_span || cpu != image.guest_cpu_address)
                        return commit_reject("pinned_image");
                    if (packed_r16) {
                        const auto& live_view = texture_cache.GetImageView(image.cache_view);
                        const auto* backing = live_view.NativeBackingImage();
                        if (!backing) return commit_reject("packed_backing");
                        if (image.cache_view == packed_r16->cache_view) {
                            if (!NativePackedR16Backing(live_view, device) ||
                                backing->Handle() != packed_r16->original ||
                                backing->gpu_addr != image.guest_gpu_address ||
                                backing->cpu_addr != packed_r16->guest_cpu_address ||
                                backing->guest_size_bytes != packed_r16->guest_bytes ||
                                live_view.size.width / 2 != packed_r16->extent.width ||
                                live_view.size.height != packed_r16->extent.height)
                                return commit_reject("packed_view");
                        } else {
                            u64 peer_cpu{};
                            if (!contiguous_spans.Validate(
                                    backing->gpu_addr, backing->guest_size_bytes,
                                    [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); },
                                    &peer_cpu) ||
                                peer_cpu != backing->cpu_addr ||
                                backing->Handle() == packed_r16->original ||
                                packed_r16->Overlaps(peer_cpu, backing->guest_size_bytes))
                                return commit_reject("packed_peer");
                        }
                    }
                    if (image.is_written &&
                        std::find(native_written_images.begin(), native_written_images.end(), *id) ==
                            native_written_images.end())
                        native_written_images.push_back(*id);
                }
            }
            // A packed surface is copied back in full. No descriptor may access an
            // overlapping physical range through another image or buffer owner.
            if (packed_r16) {
                const auto disjoint = [&](u64 address, u32 bytes) {
                    u64 cpu{};
                    return contiguous_spans.Validate(
                        address, bytes,
                        [this](u64 page) { return gpu_memory->GpuToCpuAddress(page); },
                        &cpu) && !packed_r16->Overlaps(cpu, bytes);
                };
                for (const auto& uniform : resources->uniform_buffers)
                    if (!disjoint(uniform.gpu_address, uniform.bytes))
                        return commit_reject("disjoint_uniform");
                for (std::size_t i = 0; i < resources->storage_buffers.size(); ++i) {
                    if (resources->StorageNullAllowed(i)) continue;
                    const auto& storage = resources->storage_buffers[i];
                    if (!disjoint(storage.gpu_address, storage.bytes))
                        return commit_reject("disjoint_storage");
                }
                for (const auto& texel : native_texels)
                    if (!disjoint(texel.guest_gpu_address, texel.guest_bytes))
                        return commit_reject("disjoint_texel");
                // Reject a repeated binding of the same view as well as a
                // distinct view of the same backing image.
                if (std::count_if(pinned_lifetime->images.begin(), pinned_lifetime->images.end(),
                        [&](const auto& image) { return image.cache_view == packed_r16->cache_view; }) != 1)
                    return commit_reject("packed_count");
            }
            // Compare every descriptor (including read-only CBUF/SSBO/texels)
            // to the actual VkBuffer selected during ConfigureNative. A
            // physically identical GMMU mapping can now have a new owner
            // after a cache merge or eviction during the intervening reads.
            if (staged_native_buffers.size() != resources->uniform_buffers.size() +
                    resources->storage_buffers.size() + native_texels.size())
                return commit_reject("buffer_count");
            for (const auto& binding : staged_native_buffers) {
                if (binding.null_buffer) continue;
                u64 cpu{};
                if (!contiguous_spans.Validate(
                        binding.gpu, binding.bytes,
                        [this](u64 page) {
                            return gpu_memory->GpuToCpuAddress(page);
                        }, &cpu) || cpu != binding.physical)
                    return commit_reject("binding_mapping");
                const auto [buffer, offset] =
                    buffer_cache.LookupCPUBuffer(binding.physical, binding.bytes);
                if (!buffer || buffer->IsFallback() || buffer->Handle() != binding.handle ||
                    buffer->DeviceAddress() != binding.address || offset != binding.offset)
                    return commit_reject("binding_lookup");
                buffer->MarkUsage(offset, binding.bytes);
            }
        }

        const auto dim = launch.grid;
        scheduler.Record([](vk::CommandBuffer cmdbuf) {
            cmdbuf.PipelineBarrier(
                vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, COMPUTE_INPUT_BARRIER);
        });
        scheduler.Record([pipeline, dim, packed_r16](vk::CommandBuffer cmdbuf) {
            if (!pipeline->IsBound()) return;
            if (packed_r16) CopyNativePackedR16(cmdbuf, *packed_r16, false);
            cmdbuf.Dispatch(dim[0], dim[1], dim[2]);
            if (packed_r16) CopyNativePackedR16(cmdbuf, *packed_r16, true);
            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                   COMPUTE_CONSUMER_STAGES, 0, COMPUTE_WRITE_BARRIER);
        });
        // Publish only after the actual dispatch closure was accepted. Both
        // cache locks remain held: rejected submission never dirties RAM,
        // and no lookup may allocate or change the validated VkBuffer.
        for (const auto& binding : staged_native_buffers) {
            if (binding.is_written && !binding.null_buffer)
                buffer_cache.CommitRegisteredBufferWrite(binding.physical, binding.bytes);
        }
        for (const auto id : native_written_images)
            texture_cache.MarkModification(id);
        if (texture_commit_lock.owns_lock())
            texture_commit_lock.unlock();
        buffer_commit_lock.unlock();
        // Scheduler::Record is deferred, and Vulkan keeps using the pipeline
        // after vkCmdDispatch. Retain ownership through the GPU fence, not
        // merely until the C++ renderer returns to the QMD scheduler.
        // Successful submissions already hold their exact timeline owner.
        // Cancel exception/early-return recovery before normal retirement.
        native_compute_retirement.Cancel();
        if (pinned_lifetime)
            Shader::Ampere::RetainNativeComputeUntilGpuTick(
                scheduler, fence_manager, std::move(pinned_lifetime));
        else
            Shader::Ampere::RetainNativeComputeUntilGpuTick(
                scheduler, fence_manager, std::move(pipeline));
        return true;
    } catch (const std::exception& error) {
        LOG_WARNING(Render_Vulkan, "Native QMD3 Compute refused: {}", error.what());
#ifdef PS5_NATIVE
        static std::atomic<u32> refused_logs{};
        const auto count = refused_logs.fetch_add(1, std::memory_order_relaxed) + 1;
        if (count <= 16 || (count & (count - 1)) == 0) {
            const int length = static_cast<int>(
                (std::min)(std::strlen(error.what()), std::size_t{160}));
            std::fprintf(stderr, "EDEN_NS2_COMPUTE_REFUSED count=%u error=%.*s\n",
                         count, length, error.what());
        }
#endif
        return NativeComputeReject(__LINE__);
    }
}
#endif

void RasterizerVulkan::DispatchCompute() {
    FlushWork();
#ifdef PS5_NATIVE
    if (scheduler.PreflightDrawCommands() &&
        ::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)) {
        ::Eden::Performance::scheduler_preflight_dispatches.fetch_add(
            1, std::memory_order_relaxed);
    }
#endif
    gpu_memory->FlushCaching();
    const auto& qmd{kepler_compute->launch_description};
    auto indirect_address = kepler_compute->GetIndirectComputeAddress();
    std::array<u32, 3> dim{qmd.grid_dim_x, qmd.grid_dim_y, qmd.grid_dim_z};
    // An indirect command spans three guest words, not necessarily one
    // physical allocation. Gather fragmented mappings before cache locks:
    // ReadBlock flushes GPU owners and may acquire the same cache mutexes.
    if (indirect_address.has_value()) {
        const auto address = *indirect_address;
        constexpr size_t bytes = 3 * sizeof(u32);
        if (address % sizeof(u32) != 0) {
            return;
        }
        if (!gpu_memory->IsGranularRange(address, bytes) &&
            !gpu_memory->IsContinuousRange(address, bytes)) {
            if (!gpu_memory->IsFullyMappedRange(address, bytes)) {
                return;
            }
            gpu_memory->ReadBlock(address, dim.data(), bytes);
            indirect_address.reset();
        }
    }
    // A direct dispatch with an empty axis launches no workgroups. Do not
    // publish storage/image writes for a command that cannot execute a shader.
    if (!indirect_address && (dim[0] == 0 || dim[1] == 0 || dim[2] == 0)) {
        return;
    }
    // Reject invalid direct (including gathered) dimensions before configuring
    // descriptors or marking guest storage as GPU-written.
    if (!indirect_address) {
        const std::array<u32, 3> max_dim{device.GetMaxComputeWorkGroupCount()};
        if (dim[0] > max_dim[0] || dim[1] > max_dim[1] || dim[2] > max_dim[2]) {
            return;
        }
    }
    ComputePipeline* pipeline{pipeline_cache.CurrentComputePipeline()};
    if (!pipeline) {
        return;
    }
#ifdef PS5_NATIVE
    // Select first: descriptor-free compute dispatches must not drain the
    // legacy 1024-entry guest queue. After a real wait, consume guest page
    // invalidations and reselect the possibly changed compute shader.
    bool initial_compute_descriptor_drain = false;
    if (pipeline->HasDescriptorEntries() &&
        guest_descriptor_queue.PreflightGuestDraw([this] { scheduler.WaitWorker(); },
                                                pipeline->DescriptorEntryReservation())) {
        initial_compute_descriptor_drain = true;
        gpu_memory->FlushCaching();
        pipeline = pipeline_cache.CurrentComputePipeline();
        if (!pipeline) return;
    }
#endif
#ifdef PS5_NATIVE
    // Compute reuses same-generation identical descriptor payloads.
    // Pre-drain guaranteed allocations, not uncertain changed payloads,
    // while neither guest cache is locked.
    // Worker drains can publish guest shader/descriptor invalidations.
    for (unsigned preflight = 0; preflight != 2; ++preflight) {
        // No preceding worker drain means neither the descriptor cursor nor
        // the selected shader changed since the first exact-capacity probe.
        if (preflight == 0 && !initial_compute_descriptor_drain) break;
        if (!pipeline->HasDescriptorEntries() ||
            !guest_descriptor_queue.PreflightExactGuestDraw(
                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation()))
            break;
        gpu_memory->FlushCaching();
        pipeline = pipeline_cache.CurrentComputePipeline();
        if (!pipeline) return;
    }
    if (pipeline->CanUseDescriptorBuffer() &&
        descriptor_buffer_ring.PreflightFrameReuse(scheduler)) {
        gpu_memory->FlushCaching();
        pipeline = pipeline_cache.CurrentComputePipeline();
        if (!pipeline) return;
        if (pipeline->HasDescriptorEntries() &&
            guest_descriptor_queue.PreflightExactGuestDraw(
                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation())) {
            gpu_memory->FlushCaching();
            pipeline = pipeline_cache.CurrentComputePipeline();
            if (!pipeline) return;
        }
    }
    if (descriptor_buffer_ring.PreflightCapacity(
            scheduler, pipeline->DescriptorRingPreflightSize())) {
        gpu_memory->FlushCaching();
        pipeline = pipeline_cache.CurrentComputePipeline();
        if (!pipeline) return;
        if (pipeline->HasDescriptorEntries() &&
            guest_descriptor_queue.PreflightExactGuestDraw(
                [this] { scheduler.WaitWorker(); }, pipeline->DescriptorEntryReservation())) {
            gpu_memory->FlushCaching();
            pipeline = pipeline_cache.CurrentComputePipeline();
            if (!pipeline) return;
        }
    }
#endif
#ifdef PS5_NATIVE
    // Descriptor storage is bounded by this shader's immutable layout.
    // Reserve on the GPU owner thread BEFORE cache-pair acquisition.
    pipeline->PreflightDescriptorScratch();
#endif
    SCOPE_EXIT { SyncProbe(scheduler, "dispatch", pipeline); };
#ifdef PS5_NATIVE
    // P0.3: sampled compute lock wait versus time spent holding both guest
    // caches. No fence, shader, descriptor or lock ordering change.
    const bool compute_sample = ::Eden::Performance::ShouldSampleCacheDraw();
    ::Eden::Performance::CachePhaseTimer compute_pair_wait{
        ::Eden::Performance::CachePhase::ComputePairWait, compute_sample};
#endif
    std::scoped_lock lock{texture_cache.mutex, buffer_cache.mutex};
#ifdef PS5_NATIVE
    compute_pair_wait.Stop();
    ::Eden::Performance::CachePhaseTimer compute_pair_held{
        ::Eden::Performance::CachePhase::ComputePairHeld, compute_sample};
    ::Eden::Performance::CachePhaseTimer compute_configure{
        ::Eden::Performance::CachePhase::ComputeConfigure, compute_sample};
#endif
    if (!pipeline->Configure(*kepler_compute, *gpu_memory, scheduler, buffer_cache,
                             texture_cache)) {
        return;
    }
#ifdef PS5_NATIVE
    compute_configure.Stop();
#endif

    if (indirect_address) {
        // DispatchIndirect
        static constexpr auto sync_info = VideoCommon::ObtainBufferSynchronize::FullSynchronize;
        // Indirect arguments are read, not overwritten. Preserve GPU dirty bytes.
        const auto post_op = VideoCommon::ObtainBufferOperation::DoNothing;
        const auto [buffer, offset] =
            buffer_cache.ObtainBuffer(*indirect_address, 12, sync_info, post_op);
        // A fallback VkBuffer can have a handle but no guest storage.
        if (!buffer || buffer->IsFallback() || buffer->SizeBytes() < 12 || offset % 4 != 0 ||
            offset > buffer->SizeBytes() - 12 || buffer->Handle() == VK_NULL_HANDLE) {
            return;
        }
        buffer->MarkUsage(offset, 12);
        scheduler.RequestOutsideRenderPassOperationContext();
        // Lichii #1246: keep the input barrier in the dispatch command. Vulkan
        // ordering is unchanged, but one scheduler/worker command disappears.
        scheduler.Record([pipeline, indirect_buffer = buffer->Handle(),
                          indirect_offset = offset](vk::CommandBuffer cmdbuf) {
            // Indirect arguments are an API read dependency, not an optional
            // development compute-write barrier.
            cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,
                                   VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                       VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                                   0, COMPUTE_INPUT_BARRIER);
            if (!pipeline->IsBound()) {
                return;
            }
            cmdbuf.DispatchIndirect(indirect_buffer, indirect_offset);
            if (::Eden::DevVulkan::compute_barriers)
                cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, COMPUTE_CONSUMER_STAGES, 0,
                                       COMPUTE_WRITE_BARRIER);
        });
        return;
    }
    scheduler.RequestOutsideRenderPassOperationContext();
    static constexpr VkMemoryBarrier READ_BARRIER{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .pNext = nullptr,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT,
    };
    // Lichii #1246: this barrier was a separate scheduler command although
    // nothing records Vulkan work between it and the dispatch.
    scheduler.Record([pipeline, dim](vk::CommandBuffer cmdbuf) {
        cmdbuf.PipelineBarrier(vk::PIPELINE_STAGE_GRAPHICS_COMPUTE_TRANSFER,
                               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, READ_BARRIER);
        if (!pipeline->IsBound()) {
            return;
        }
        cmdbuf.Dispatch(dim[0], dim[1], dim[2]);
        if (::Eden::DevVulkan::compute_barriers)
            cmdbuf.PipelineBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, COMPUTE_CONSUMER_STAGES, 0,
                                   COMPUTE_WRITE_BARRIER);
    });

    // Log compute dispatch
    if (GPU::Logging::IsActive() &&
        Settings::values.gpu_log_vulkan_calls.GetValue()) {
        const std::string params = fmt::format("groupCountX={}, groupCountY={}, groupCountZ={}",
            dim[0], dim[1], dim[2]);
        GPU::Logging::GPULogger::GetInstance().LogVulkanCall(
            "vkCmdDispatch", params, VK_SUCCESS);
    }
}

void RasterizerVulkan::ResetCounter(VideoCommon::QueryType type) {
    switch (type) {
    case VideoCommon::QueryType::ZPassPixelCount64:
    case VideoCommon::QueryType::StreamingByteCount:
    case VideoCommon::QueryType::StreamingPrimitivesSucceeded:
    case VideoCommon::QueryType::VtgPrimitivesOut:
        query_cache.CounterReset(type);
        return;
    default:
        LOG_DEBUG(Render_Vulkan, "Unimplemented counter reset={}", type);
        return;
    }
}

void RasterizerVulkan::Query(GPUVAddr gpu_addr, VideoCommon::QueryType type,
                             VideoCommon::QueryPropertiesFlags flags, u32 payload, u32 subreport) {
    query_cache.CounterReport(gpu_addr, type, flags, payload, subreport);
}

void RasterizerVulkan::BindGraphicsUniformBuffer(size_t stage, u32 index, GPUVAddr gpu_addr,
                                                 u32 size) {
    buffer_cache.BindGraphicsUniformBuffer(stage, index, gpu_addr, size);
}

void Vulkan::RasterizerVulkan::DisableGraphicsUniformBuffer(size_t stage, u32 index) {
    buffer_cache.DisableGraphicsUniformBuffer(stage, index);
}

void RasterizerVulkan::FlushAll() {}

void RasterizerVulkan::FlushRegion(DAddr addr, u64 size, VideoCommon::CacheType which) {
    if (addr == 0 || size == 0) {
        return;
    }
    // No guest image ever overlapped these CPU pages: no texture readback.
    // Unknown, large or previously registered pages keep the original lock.
    if (True(which & VideoCommon::CacheType::TextureCache) &&
        !::Eden::ImagePages::NeverHeld(addr, size)) {
#ifdef PS5_NATIVE
        if (native_texture_read_lock_owner == this) {
            // Our caller already holds texture_cache.mutex. Preserve the
            // exact GPU-dirty readback, but never recursively lock a
            // non-recursive shared cache mutex on a native TIC/TSC read.
            texture_cache.DownloadMemory(addr, size);
        } else
#endif
        {
            std::scoped_lock lock{texture_cache.mutex};
            texture_cache.DownloadMemory(addr, size);
        }
    }
    // DownloadMemory visits registered buffers only. Pages with no
    // registration history cannot require a buffer readback or mutex.
    // Unknown/large spans conservatively execute the original path.
    if (True(which & VideoCommon::CacheType::BufferCache) &&
        !::Eden::BufferPages::NeverRegistered(addr, size)) {
        std::scoped_lock lock{buffer_cache.mutex};
        buffer_cache.DownloadMemory(addr, size);
    }
    if ((True(which & VideoCommon::CacheType::QueryCache))) {
        query_cache.FlushRegion(addr, size);
    }
}

bool RasterizerVulkan::MustFlushRegion(DAddr addr, u64 size, VideoCommon::CacheType which) {
    // A buffer GPU-dirty range requires a registered buffer. Never skip
    // the test for an unknown or formerly registered CPU page.
    if (True(which & VideoCommon::CacheType::BufferCache) &&
        !::Eden::BufferPages::NeverRegistered(addr, size)) {
        std::scoped_lock lock{buffer_cache.mutex};
        if (buffer_cache.IsRegionGpuModified(addr, size)) {
            return true;
        }
    }
    // The PS5 native Vulkan build selects this rasterizer instead of
    // vk_rasterizer.cpp. TU104 MME_DMA_READ probes QueryCache-only dirty
    // reports before retiring their host fences. Query coherence cannot
    // depend on the texture accuracy preset or BufferCache ownership.
    if (True(which & VideoCommon::CacheType::QueryCache) &&
        query_cache.IsRegionGpuModified(addr, size)) {
        return true;
    }
    if (!Settings::IsGPULevelHigh()) {
        return false;
    }
    // Zero-size queries preserve old behavior; known-empty valid pages
    // cannot contain any GPU-modified texture requiring a guest readback.
    if (True(which & VideoCommon::CacheType::TextureCache) &&
        (size == 0 || !::Eden::ImagePages::NeverHeld(addr, size))) {
        std::scoped_lock lock{texture_cache.mutex};
        return texture_cache.IsRegionGpuModified(addr, size);
    }
    return false;
}

namespace {
// FC27 buffer-cache lock hand-off. The paired guest cache locks are held for
// about 6 us per draw (sampled pair_held), while a guest thread that blocks on
// buffer_cache.mutex pays a sleep/wake round trip (about 30 us mean wait in
// the 5 s windows of the 19/12 session). Spin for a short, bounded time so a
// short hold completes without that round trip; the original blocking lock
// stays the fallback. Detailed profiling returns false here so GuestCacheLock
// keeps its own try_lock spin and contention accounting unchanged.
bool TryLockGuestBufferCacheBriefly(std::recursive_mutex& mutex) {
    if (::Eden::Performance::detailed_gpu_profile.load(std::memory_order_relaxed)) {
        return false;
    }
#if defined(__x86_64__) || defined(__i386__)
    constexpr unsigned kMaxPause = 256;
    for (unsigned i = 0; i < kMaxPause; ++i) {
        if (mutex.try_lock()) {
            return true;
        }
        __builtin_ia32_pause();
    }
#else
    (void)mutex;
#endif
    return false;
}
} // namespace

VideoCore::RasterizerDownloadArea RasterizerVulkan::GetFlushArea(DAddr addr, u64 size) {
    ::Eden::Performance::DiagnosticTimer guest_read_timer(::Eden::Performance::guest_cpu_read);
    const VideoCore::RasterizerDownloadArea clean_area{
        .start_address = Common::AlignDown(addr, Core::DEVICE_PAGESIZE),
        .end_address = Common::AlignUp(addr + size, Core::DEVICE_PAGESIZE),
        .preemtive = true,
    };
    // A clean/never-held texture page does not prove that a GPU-written
    // storage buffer is current in guest memory. Query each cache independently:
    // never-owned pages remain lock-free, and no two cache locks are nested.
    std::optional<VideoCore::RasterizerDownloadArea> texture_area;
    if (!::Eden::ImagePages::NeverHeld(addr, size)) {
        ::Eden::Performance::GuestCacheLock(texture_cache.mutex, true);
        std::lock_guard lock{texture_cache.mutex, std::adopt_lock};
        texture_area = texture_cache.GetFlushArea(addr, size);
    }
    if (texture_area && !texture_area->preemtive) {
        // The existing GPU sync flushes both cache domains.
        return *texture_area;
    }
    auto area = texture_area.value_or(clean_area);
    // Core::Memory caches the returned interval, not just the original
    // scalar read. A preemptive texture can extend over other GPU-written
    // buffers. Check EVERY byte the caller may subsequently read without
    // re-entering GetFlushArea. Keep the original texture extent when clean.
    const DAddr buffer_start = area.start_address;
    const u64 buffer_size = area.end_address - buffer_start;
    if (!::Eden::BufferPages::NeverRegistered(buffer_start, buffer_size)) {
        if (!TryLockGuestBufferCacheBriefly(buffer_cache.mutex)) {
            ::Eden::Performance::GuestCacheLock(buffer_cache.mutex, false);
        }
        std::lock_guard lock{buffer_cache.mutex, std::adopt_lock};
        if (buffer_cache.IsRegionGpuModified(buffer_start, buffer_size)) {
            // Preserve the real GPU ownership and the existing ordered
            // FlushRegion on the GPU worker. Do not certify stale siblings.
            area.preemtive = false;
        }
    }
    return area;
}

void RasterizerVulkan::InvalidateRegion(DAddr addr, u64 size, VideoCommon::CacheType which) {
    if (addr == 0 || size == 0) {
        return;
    }
    // The monotonic image page map is published before registration.
    // Only bypass the texture mutex when the range never held an image.
    if (True(which & VideoCommon::CacheType::TextureCache) &&
        !::Eden::ImagePages::NeverHeld(addr, size)) {
        std::scoped_lock lock{texture_cache.mutex};
        texture_cache.WriteMemory(addr, size);
    }
    // A buffer cannot have GPU-owned content before its first registration.
    // NeverRegistered fails closed for unknown or large ranges; future buffer
    // registrations start CPU-dirty, so their first upload is unaffected.
    if (True(which & VideoCommon::CacheType::BufferCache) &&
        !::Eden::BufferPages::NeverRegistered(addr, size)) {
        std::scoped_lock lock{buffer_cache.mutex};
        buffer_cache.WriteMemory(addr, size);
    }
    if ((True(which & VideoCommon::CacheType::QueryCache))) {
        query_cache.InvalidateRegion(addr, size);
    }
    if ((True(which & VideoCommon::CacheType::ShaderCache))) {
        pipeline_cache.InvalidateRegion(addr, size);
    }
}

void RasterizerVulkan::InnerInvalidation(std::span<const std::pair<DAddr, std::size_t>> sequences) {
    // One owner-witness traversal for the whole batch. Texture and buffer
    // page occupancy are monotonic, independently published before cache
    // registration. Preserve the original texture -> buffer -> shader order.
    // Stop probing a domain once an overlapping range is known.
    bool texture_may_overlap = false;
    bool buffer_may_overlap = false;
    for (const auto& [addr, size] : sequences) {
        if (!texture_may_overlap && !::Eden::ImagePages::NeverHeld(addr, size))
            texture_may_overlap = true;
        if (!buffer_may_overlap && !::Eden::BufferPages::NeverRegistered(addr, size))
            buffer_may_overlap = true;
        if (texture_may_overlap && buffer_may_overlap) break;
    }
    if (texture_may_overlap) {
        std::scoped_lock lock{texture_cache.mutex};
        for (const auto& [addr, size] : sequences) {
            // Recheck under the texture mutex, so a concurrent registration
            // cannot be mistaken for an image-free page in a mixed batch.
            if (!::Eden::ImagePages::NeverHeld(addr, size)) {
                texture_cache.WriteMemory(addr, size);
            }
        }
    }
    // BufferPages::Mark publishes before insertion; a future registration
    // begins CPU-dirty. The shared preflight above still fails closed for
    // unknown/large ranges. Keep rechecks under the original cache mutex.
    if (buffer_may_overlap) {
        std::scoped_lock lock{buffer_cache.mutex};
        // Claim the ENTIRE CPU-write batch before WriteMemory on any range.
        // Otherwise its GPU sibling download may overwrite a later write
        // within the same page (Lichii #1328). The lock and draw order stay.
        buffer_cache.ClaimCpuWrites(sequences);
        for (const auto& [addr, size] : sequences) {
            if (!::Eden::BufferPages::NeverRegistered(addr, size)) {
                buffer_cache.WriteMemory(addr, size);
            }
        }
    }
    {
        for (const auto& [addr, size] : sequences) {
            query_cache.InvalidateRegion(addr, size);
            pipeline_cache.InvalidateRegion(addr, size);
        }
    }
}

bool RasterizerVulkan::OnCPUWrite(DAddr addr, u64 size) {
    ::Eden::Performance::BatchedGuestWriteTimer guest_write_timer;
    const bool sample_guest_write = ::Eden::Performance::ShouldSampleGuestWrite();
    DEBUG_ASSERT(addr != 0 || size != 0);
    // Buffer and texture page evidence independently guards their mutexes.
    // Shader invalidation always runs, even if neither cache ever owned a page.
    if (!::Eden::BufferPages::NeverRegistered(addr, size)) {
        // Lichii #1518, adapted to Encore's single GPU worker: changing host
        // page protection can take microseconds and must not happen while the
        // guest CPU owns buffer_cache.mutex. Only non-GPU-owner threads defer
        // UNTRACK (-1) updates; tracking (+1) remains immediate. The device
        // memory epoch keeps Unmap from recycling a backing before those
        // deferred changes have landed.
        static thread_local VideoCommon::DeferredPageCaching deferred;
        const bool defer =
            VideoCommon::t_deferred_page_caching == nullptr &&
            !VideoCommon::GPUThread::IsWorkerThread();
        bool gpu_modified = false;
        bool apply_deferred = false;
        {
            ::Eden::Performance::CachePhaseTimer buffer_wait{
                ::Eden::Performance::CachePhase::GuestWriteBufferWait,
                sample_guest_write};
            if (!TryLockGuestBufferCacheBriefly(buffer_cache.mutex)) {
                ::Eden::Performance::GuestCacheLock(buffer_cache.mutex, false);
            }
            buffer_wait.Stop();
            std::lock_guard lock{buffer_cache.mutex, std::adopt_lock};
            ::Eden::Performance::CachePhaseTimer buffer_work{
                ::Eden::Performance::CachePhase::GuestWriteBufferWork,
                sample_guest_write};
            if (defer) {
                VideoCommon::t_deferred_page_caching = &deferred;
            }
            gpu_modified = buffer_cache.OnCPUWrite(addr, size);
            if (!gpu_modified) {
                (void)::Eden::BufferWriteAhead::MarkFollowingPages(
                    static_cast<std::uint64_t>(addr),
                    static_cast<std::uint64_t>(size),
                    ::Eden::Performance::cpu_write_ahead.load(
                        std::memory_order_relaxed),
                    [&](std::uint64_t page, std::uint64_t span) {
                        return buffer_cache.IsRegionRegistered(
                            static_cast<DAddr>(page), span);
                    },
                    [&](std::uint64_t page, std::uint64_t span) {
                        return buffer_cache.OnCPUWrite(
                            static_cast<DAddr>(page), span);
                    });
            }
            if (defer) {
                VideoCommon::t_deferred_page_caching = nullptr;
                if (!deferred.Empty()) {
                    device_memory.BeginDeferredCachedUpdates();
                    apply_deferred = true;
                }
            }
        }
        if (apply_deferred) {
            deferred.ApplyAll();
            device_memory.EndDeferredCachedUpdates();
        }
        if (gpu_modified) {
            return true;
        }
    }
    // ImagePages is monotonically published before texture slot insertion.
    // Only never-held small ranges may skip the texture-cache mutex; unknown
    // and previously registered pages retain the full invalidation path.
    if (!::Eden::ImagePages::NeverHeld(addr, size)) {
        ::Eden::Performance::CachePhaseTimer texture_wait{
            ::Eden::Performance::CachePhase::GuestWriteTextureWait, sample_guest_write};
        ::Eden::Performance::GuestCacheLock(texture_cache.mutex, true);
        texture_wait.Stop();
        std::lock_guard lock{texture_cache.mutex, std::adopt_lock};
        ::Eden::Performance::CachePhaseTimer texture_work{
            ::Eden::Performance::CachePhase::GuestWriteTextureWork, sample_guest_write};
        texture_cache.WriteMemory(addr, size);
    }
    ::Eden::Performance::CachePhaseTimer shader_invalidate{
        ::Eden::Performance::CachePhase::GuestWriteShaderInvalidate, sample_guest_write};
    pipeline_cache.InvalidateRegion(addr, size);
    return false;
}

void RasterizerVulkan::OnCacheInvalidations(std::span<const std::pair<DAddr, u64>> ranges) {
    // One owner-witness pass for the complete collected batch, as in
    // InnerInvalidation. Each witness is monotonic and fails closed; once both
    // cache domains may overlap, no later range can change the lock decision.
    bool may_claim_buffer = false;
    bool may_touch_texture = false;
    for (const auto& [addr, size] : ranges) {
        if (addr == 0 || size == 0) continue;
        if (!may_claim_buffer && !::Eden::BufferPages::NeverRegistered(addr, size))
            may_claim_buffer = true;
        if (!may_touch_texture && !::Eden::ImagePages::NeverHeld(addr, size))
            may_touch_texture = true;
        if (may_claim_buffer && may_touch_texture) break;
    }
    // GPU-collected write batches acquire each cache domain only once. Claim
    // still precedes every BufferCache write/readback below.
    if (may_touch_texture) {
        std::scoped_lock lock{texture_cache.mutex};
        for (const auto& [addr, size] : ranges) {
            if (addr != 0 && size != 0 && !::Eden::ImagePages::NeverHeld(addr, size)) {
                texture_cache.WriteMemory(addr, size);
            }
        }
    }
    if (may_claim_buffer) {
        // Lichii 5e428570 / f5edeab: claim and apply the complete buffer batch
        // under ONE acquisition. Texture state was handled above and is independent.
        // Claim must precede BufferCache::WriteMemory so a sibling GPU download
        // cannot overwrite a later CPU write from this same collected batch.
        std::scoped_lock lock{buffer_cache.mutex};
        buffer_cache.ClaimCpuWrites(ranges);
        for (const auto& [addr, size] : ranges) {
            if (addr != 0 && size != 0 && !::Eden::BufferPages::NeverRegistered(addr, size)) {
                buffer_cache.WriteMemory(addr, size);
            }
        }
    }
    // Guest shaders always observe invalidation, including writes into
    // pages that have never held a BufferCache or TextureCache allocation.
    for (const auto& [addr, size] : ranges) {
        if (addr != 0 && size != 0) {
            pipeline_cache.InvalidateRegion(addr, size);
        }
    }
}

void RasterizerVulkan::OnCacheInvalidation(DAddr addr, u64 size) {
    if (addr == 0 || size == 0) {
        return;
    }

    // A never-owned image page cannot have texture descriptors to evict.
    // Unknown, large and previously mapped spans still acquire the mutex.
    if (!::Eden::ImagePages::NeverHeld(addr, size)) {
        std::scoped_lock lock{texture_cache.mutex};
        texture_cache.WriteMemory(addr, size);
    }
    // Unowned pages cannot contain stale buffer data. Preserve the
    // shader invalidation regardless of buffer ownership.
    if (!::Eden::BufferPages::NeverRegistered(addr, size)) {
        std::scoped_lock lock{buffer_cache.mutex};
        buffer_cache.WriteMemory(addr, size);
    }
    pipeline_cache.InvalidateRegion(addr, size);
}

void RasterizerVulkan::InvalidateGPUCache() {
    gpu.InvalidateGPUCache();
}

void RasterizerVulkan::UnmapMemory(DAddr addr, u64 size) {
    // ImagePages tracks CPU-addressed registered images monotonically.
    // Do not contend on the texture mutex if this unmapped CPU range
    // could never own an image; unknown/large ranges retain full work.
    if (!::Eden::ImagePages::NeverHeld(addr, size)) {
        std::scoped_lock lock{texture_cache.mutex};
        texture_cache.UnmapMemory(addr, size);
    }
    // A never-registered CPU page cannot reference a cached GPU buffer.
    // The monotonic owner witness fails closed on unknown or large ranges;
    // a buffer registered later begins CPU-dirty and uploads normally.
    if (!::Eden::BufferPages::NeverRegistered(addr, size)) {
        std::scoped_lock lock{buffer_cache.mutex};
        buffer_cache.WriteMemory(addr, size, false);
    }
    pipeline_cache.OnCacheInvalidation(addr, size);
}

void RasterizerVulkan::ModifyGPUMemory(size_t as_id, GPUVAddr addr, u64 size) {
    {
        std::scoped_lock lock{texture_cache.mutex};
        texture_cache.UnmapGPUMemory(as_id, addr, size);
    }
    buffer_cache.UnmapGPUMemory(as_id, addr, size);
}

void RasterizerVulkan::SignalFence(std::function<void()>&& func) {
    fence_manager.SignalFence(std::move(func));
}

void RasterizerVulkan::SyncOperation(std::function<void()>&& func) {
    fence_manager.SyncOperation(std::move(func));
}

void RasterizerVulkan::SignalSyncPoint(u32 value) {
    fence_manager.SignalSyncPoint(value);
}

#ifdef PS5_NATIVE
bool RasterizerVulkan::SignalNativeSyncPoint(u32 value) {
    fence_manager.SignalNativeSyncPoint(value);
    return true;
}
bool RasterizerVulkan::SignalNativeFence(std::function<void()>&& func) {
    fence_manager.SignalNativeFence(std::move(func));
    return true;
}
#endif

void RasterizerVulkan::SignalReference() {
    fence_manager.SignalReference();
}

size_t RasterizerVulkan::CommitSyncOperations() {
    return fence_manager.CommitSyncOperations();
}

void RasterizerVulkan::ReleaseFences(bool force) {
    if (force) {
        ::Eden::Performance::DiagnosticTimer drain_timer(::Eden::Performance::gpu_fence_drain);
        fence_manager.WaitPendingFences(force);
    } else {
        fence_manager.WaitPendingFences(force);
    }
}

void RasterizerVulkan::FlushAndInvalidateRegion(DAddr addr, u64 size,
                                                VideoCommon::CacheType which) {
    if (Settings::IsGPULevelHigh()) {
        FlushRegion(addr, size, which);
    }
    InvalidateRegion(addr, size, which);
}

void RasterizerVulkan::WaitForIdle() {
    // Everything but wait pixel operations. This intentionally includes FRAGMENT_SHADER_BIT because
    // fragment shaders can still write storage buffers.
    VkPipelineStageFlags flags =
        VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
        VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_TESSELLATION_CONTROL_SHADER_BIT |
        VK_PIPELINE_STAGE_TESSELLATION_EVALUATION_SHADER_BIT |
        VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    if (device.IsExtTransformFeedbackSupported()) {
        flags |= VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT;
    }

    query_cache.NotifyWFI();

    scheduler.RequestOutsideRenderPassOperationContext();
    scheduler.Record([flags](vk::CommandBuffer cmdbuf) {
        // A reusable event that is never reset only orders its first signal and, without a
        // memory barrier, does not make earlier GPU writes visible to subsequent commands.
        // A pipeline barrier expresses both the execution dependency and the guest WFI memory
        // visibility on every invocation. Adapted from Lichii #295 / 73bcdc059d.
        static constexpr VkMemoryBarrier WFI_BARRIER{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
            .pNext = nullptr,
            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
        };
        cmdbuf.PipelineBarrier(flags, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, WFI_BARRIER);
    });
    fence_manager.SignalOrdering();
}

void RasterizerVulkan::FragmentBarrier() {
    // We already put barriers when a render pass finishes
    scheduler.RequestOutsideRenderPassOperationContext();
}

void RasterizerVulkan::TiledCacheBarrier() {
    // TODO: Implementing tiled barriers requires rewriting a good chunk of the Vulkan backend
}

void RasterizerVulkan::FlushCommands() {
#ifdef PS5_NATIVE
    // draw_counter measures graphics batching, not whether Vulkan work exists.
    // DMA fills/copies and image transfers can record scheduler commands without
    // any graphics draw. Conversely, a fence/explicit scheduler flush may have
    // already submitted the current recording. Use the selected native
    // scheduler's command epoch as the end-of-list authority.
    draw_counter = 0;
    if (!scheduler.RecordedSinceSubmit()) {
        return;
    }
#else
    if (draw_counter == 0) {
        return;
    }
    draw_counter = 0;
#endif
    scheduler.Flush();
}

void RasterizerVulkan::TickFrame() {
    draw_counter = 0;
    guest_descriptor_queue.TickFrame();
    compute_pass_descriptor_queue.TickFrame();
    descriptor_buffer_ring.TickFrame();
    fence_manager.TickFrame();
    staging_pool.TickFrame();
#ifdef PS5_NATIVE
    // C01/C03: identify who holds the cache lock during frame housekeeping.
    // One of 16 frames with detailed logging; no clocks or changed locks in
    // quiet release. Wait and held intervals use disjoint timer scopes.
    const bool frame_sample = ::Eden::Performance::ShouldSampleCacheFrame();
#endif
#ifdef PS5_NATIVE
    // Both native caches share the same RADV/PS5 GPU-memory budget.
    // Query ONCE before either guest cache mutex, retaining original
    // texture and buffer GC thresholds and retirement ordering.
    const std::optional<u64> frame_memory_usage =
        texture_cache_runtime.CanReportMemoryUsage()
            ? std::optional<u64>{texture_cache_runtime.GetDeviceMemoryUsage()}
            : std::nullopt;
#endif
    {
#ifdef PS5_NATIVE
        ::Eden::Performance::CachePhaseTimer texture_wait{
            ::Eden::Performance::CachePhase::FrameTextureWait, frame_sample};
#endif
        std::scoped_lock lock{texture_cache.mutex};
#ifdef PS5_NATIVE
        texture_wait.Stop();
        ::Eden::Performance::CachePhaseTimer texture_held{
            ::Eden::Performance::CachePhase::FrameTextureHeld, frame_sample};
#endif
#ifdef PS5_NATIVE
        // Deferred BCn guest reads can flush GPU-owned texture pages. The
        // frame already owns texture_cache.mutex; retain the readback without
        // attempting to acquire that non-recursive mutex again.
        NativeTextureReadLockScope frame_texture_read_scope{this};
        texture_cache.TickFrame(frame_memory_usage);
#else
        texture_cache.TickFrame();
#endif
    }

    {
#ifdef PS5_NATIVE
        ::Eden::Performance::CachePhaseTimer buffer_wait{
            ::Eden::Performance::CachePhase::FrameBufferWait, frame_sample};
#endif
        std::scoped_lock lock{buffer_cache.mutex};
#ifdef PS5_NATIVE
        buffer_wait.Stop();
        ::Eden::Performance::CachePhaseTimer buffer_held{
            ::Eden::Performance::CachePhase::FrameBufferHeld, frame_sample};
#endif
#ifdef PS5_NATIVE
        buffer_cache.TickFrame(frame_memory_usage);
#else
        buffer_cache.TickFrame();
#endif
    }
}

bool RasterizerVulkan::AccelerateConditionalRendering() {
    gpu_memory->FlushCaching();
    return query_cache.AccelerateHostConditionalRendering();
}

bool RasterizerVulkan::HasDrawTransformFeedback() {
    return device.IsTransformFeedbackDrawSupported();
}

bool RasterizerVulkan::AccelerateSurfaceCopy(const Tegra::Engines::Fermi2D::Surface& src,
                                             const Tegra::Engines::Fermi2D::Surface& dst,
                                             const Tegra::Engines::Fermi2D::Config& copy_config) {
    std::scoped_lock lock{texture_cache.mutex};
    return texture_cache.BlitImage(dst, src, copy_config);
}

Tegra::Engines::AccelerateDMAInterface& RasterizerVulkan::AccessAccelerateDMA() {
    return accelerate_dma;
}

void RasterizerVulkan::AccelerateInlineToMemory(GPUVAddr address, size_t copy_size,
                                                std::span<const u8> memory) {
    auto cpu_addr = gpu_memory->GpuToCpuAddress(address);
    if (!cpu_addr) [[unlikely]] {
        gpu_memory->WriteBlock(address, memory.data(), copy_size);
        return;
    }
#ifdef PS5_NATIVE
    // One GPU VA range can cross discontiguous device-memory pages. InlineMemory,
    // texture invalidation and shader/query invalidation accept ONE CPU span:
    // their first translated DAddr must never stand in for later GMMU pages.
    // Single device-page writes keep the existing O(1) hot path. For fragmented
    // but fully mapped spans, WriteBlock invalidates EACH translated physical
    // segment before writing; it owns the same normal cache notifications.
    if (!gpu_memory->IsGranularRange(address, copy_size) &&
        !gpu_memory->IsContinuousRange(address, copy_size)) {
        if (!gpu_memory->IsFullyMappedRange(address, copy_size)) {
            return; // No partial writes into an invalid guest DMA mapping.
        }
        gpu_memory->WriteBlock(address, memory.data(), copy_size);
        return;
    }
#endif
    gpu_memory->WriteBlockUnsafe(address, memory.data(), copy_size);
    // P0.3: an unregistered page has no buffer-backed GPU dirty bytes.
    // Unknown, large and previously owned spans retain the original lock.
    if (!::Eden::BufferPages::NeverRegistered(*cpu_addr, copy_size)) {
        std::unique_lock<std::recursive_mutex> lock{buffer_cache.mutex};
        if (!buffer_cache.InlineMemory(*cpu_addr, copy_size, memory)) {
            buffer_cache.WriteMemory(*cpu_addr, copy_size);
        }
    }
    // DMA inline writes do not need the texture mutex when these CPU pages
    // have never belonged to an image. Unknown and large ranges fail closed.
    if (!::Eden::ImagePages::NeverHeld(*cpu_addr, copy_size)) {
        std::scoped_lock lock_texture{texture_cache.mutex};
        texture_cache.WriteMemory(*cpu_addr, copy_size);
    }
    pipeline_cache.InvalidateRegion(*cpu_addr, copy_size);
    query_cache.InvalidateRegion(*cpu_addr, copy_size);
}

std::optional<FramebufferTextureInfo> RasterizerVulkan::AccelerateDisplay(
    const Tegra::FramebufferConfig& config, DAddr framebuffer_addr, u32 pixel_stride) {
    if (!framebuffer_addr) {
        return {};
    }
    // Both Linux and PS5 may present after a guest page remap without another
    // draw. Commit pending GMMU/guest-write invalidations before consulting
    // accelerated image freshness. This must remain outside texture_cache.mutex
    // because InnerInvalidation acquires the cache lock itself.
    gpu_memory->FlushCaching();
    std::scoped_lock lock{texture_cache.mutex};
    const auto [image_view, scaled] =
        texture_cache.TryFindFramebufferImageView(config, framebuffer_addr);
    if (!image_view) {
        return {};
    }

    FramebufferTextureInfo info{};
    info.image = image_view->ImageHandle();
    info.image_view = image_view->Handle(Shader::TextureType::Color2D);
    // A valid guest image-map entry does not guarantee a usable Vulkan image
    // and 2D sampled view. The Linux composite path uses the same descriptor
    // contract as PS5: never publish a null sampled view without a valid
    // nullDescriptor feature. Fall back to the real guest-memory upload.
    if (info.image == VK_NULL_HANDLE || info.image_view == VK_NULL_HANDLE) {
        return {};
    }
#ifdef PS5_NATIVE
    // Use the very same optimal sampled-view VkFormat conversion as
    // ImageView::ImageView in vk_texture_cache.cpp. The guest scanout
    // framebuffer format is not an authority for an accelerated view.
    // R09 must never reinterpret a genuine SRGB/HDR image as guest UNORM.
    info.sampled_format = MaxwellToVK::SurfaceFormat(
        device, FormatType::Optimal, true, image_view->format).format;
    if (info.sampled_format == VK_FORMAT_UNDEFINED) {
        return {};
    }
    // The neural texture proxy uses sampler2D, never sampler2DMS.
    // Preserve the actual image sample count for its admission gate.
    info.sample_count = image_view->Samples();
#endif
    query_cache.NotifySegment(false);

    const auto& resolution = Settings::values.resolution_info;

    info.width = image_view->size.width;
    info.height = image_view->size.height;
    info.scaled_width = scaled ? resolution.ScaleUp(info.width) : info.width;
    info.scaled_height = scaled ? resolution.ScaleUp(info.height) : info.height;
    return info;
}

void RasterizerVulkan::LoadDiskResources(u64 title_id, std::stop_token stop_loading,
                                         const VideoCore::DiskResourceLoadCallback& callback) {
    pipeline_cache.LoadDiskResources(title_id, stop_loading, callback);
}

void RasterizerVulkan::FlushWork() {
    static constexpr u32 DRAWS_TO_DISPATCH = 512;
    const u32 CHECK_MASK = ::Eden::Performance::dispatch_mask.load(std::memory_order_relaxed);

    ++draw_counter;
    if (draw_counter >= DRAWS_TO_DISPATCH) {
        scheduler.Flush();
        draw_counter = 0;
        return;
    }
    if ((draw_counter & CHECK_MASK) == CHECK_MASK) {
        scheduler.DispatchWork();
    }
}

AccelerateDMA::AccelerateDMA(BufferCache& buffer_cache_, TextureCache& texture_cache_,
                             Scheduler& scheduler_, Tegra::MemoryManager* const& gpu_memory_)
    : buffer_cache{buffer_cache_}, texture_cache{texture_cache_}, scheduler{scheduler_},
      gpu_memory{gpu_memory_} {}

bool AccelerateDMA::BufferClear(GPUVAddr src_address, u64 amount, u32 value) {
#ifdef PS5_NATIVE
    // The DMA clear count is in u32 words. Reject zero and oversized GPU
    // fills before waiting for the guest buffer-cache mutex.
    if (amount == 0 || amount > static_cast<u64>(~u32{0}) / sizeof(u32)) {
        return false;
    }
#endif
    std::scoped_lock lock{buffer_cache.mutex};
    return buffer_cache.DMAClear(src_address, amount, value);
}

bool AccelerateDMA::BufferCopy(GPUVAddr src_address, GPUVAddr dest_address, u64 amount) {
    // Invalid DMA byte counts have no GPU buffer range; return to the
    // software path without contending on the guest buffer cache mutex.
    if (amount == 0 || amount > static_cast<u64>(~u32{0})) {
        return false;
    }
    // A buffer DMA updates guest memory without invoking the texture-cache
    // CPU-write callback. Hold both cache locks over the ownership decision
    // and copy so another thread cannot publish a newer image in between.
    // Lichii c84935f / 47d2368 / 36bfb77: only invalidate destination images
    // whose latest bytes are already in guest memory. Skip the unsafe case
    // rather than uploading stale CPU bytes over GPU-owned image contents.
    std::scoped_lock lock{buffer_cache.mutex, texture_cache.mutex};
    bool copied_gpu_bytes = false;
    boost::container::small_vector<std::pair<DAddr, size_t>, 4> gpu_written_dest;
    if (!buffer_cache.DMACopy(src_address, dest_address, amount, &copied_gpu_bytes,
                              &gpu_written_dest)) {
        return false;
    }
    if (gpu_memory && gpu_memory->UsesNativeTiling()) {
        // GPU-50 is an NS1 Maxwell coherency fix. Keep the separately owned
        // native-tiling/NS2 policy byte-for-byte equivalent to its old guard.
        if (!copied_gpu_bytes &&
            !texture_cache.IsGpuMemoryGpuModified(src_address, amount) &&
            !texture_cache.IsGpuMemoryGpuModified(dest_address, amount)) {
            texture_cache.WriteGpuMemory(dest_address, amount);
        }
    } else {
        texture_cache.WriteDmaCopy(src_address, dest_address, static_cast<size_t>(amount),
                                   gpu_written_dest);
    }
    return true;
}

template <bool IS_IMAGE_UPLOAD>
bool AccelerateDMA::DmaBufferImageCopy(const Tegra::DMA::ImageCopy& copy_info,
                                       const Tegra::DMA::BufferOperand& buffer_operand,
                                       const Tegra::DMA::ImageOperand& image_operand) {
#ifdef PS5_NATIVE
    // Invalid DMA images have no buffer-cache allocation or GPU work.
    // Reject them before the paired guest cache mutexes, so HUD bursts
    // cannot queue behind an unrelated texture update for a no-op copy.
    const u64 checked_bytes = static_cast<u64>(buffer_operand.pitch) * buffer_operand.height;
    if (checked_bytes == 0 || checked_bytes > static_cast<u64>(~u32{0})) {
        return false;
    }
#endif
    std::scoped_lock lock{buffer_cache.mutex, texture_cache.mutex};
#ifdef PS5_NATIVE
    // ObtainBuffer translates only the first GPU VA into one CPU interval.
    // A buffer spanning noncontiguous GMMU pages would upload/download
    // unrelated physical memory. The normal MaxwellDMA CPU fallback
    // supports a page-aware transfer for both image-copy directions.
    // Test the channel currently bound to this rasterizer; no stale GMMU.
    if (!gpu_memory ||
        (!gpu_memory->IsGranularRange(buffer_operand.address, checked_bytes) &&
         !gpu_memory->IsContinuousRange(buffer_operand.address, checked_bytes))) {
        return false;
    }
#endif
    const auto image_id = texture_cache.DmaImageId(image_operand, IS_IMAGE_UPLOAD);
    if (image_id == VideoCommon::NULL_IMAGE_ID) {
        return false;
    }
#ifdef PS5_NATIVE
    const u32 buffer_size = static_cast<u32>(checked_bytes);
#else
    // Widen before multiplying, then respect the u32 buffer-cache span.
    const u64 buffer_size_wide = static_cast<u64>(buffer_operand.pitch) * buffer_operand.height;
    if (buffer_size_wide > static_cast<u64>(~u32{0})) {
        return false;
    }
    const u32 buffer_size = static_cast<u32>(buffer_size_wide);
#endif
    static constexpr auto sync_info = VideoCommon::ObtainBufferSynchronize::FullSynchronize;
    // Acquisition alone must not publish a GPU write: alignment and the
    // backend handle still need to be accepted.
    static constexpr auto post_op = VideoCommon::ObtainBufferOperation::DoNothing;
    const auto [buffer, offset] =
        buffer_cache.ObtainBuffer(buffer_operand.address, buffer_size, sync_info, post_op);
    // The fallback buffer may have a valid backend handle but no guest storage.
    if (!buffer || buffer_size == 0 || buffer->SizeBytes() < buffer_size ||
        offset > buffer->SizeBytes() - buffer_size || buffer->Handle() == VK_NULL_HANDLE) {
        return false;
    }

    const auto [image, copy] = texture_cache.DmaBufferImageCopy(
        copy_info, buffer_operand, image_operand, image_id, IS_IMAGE_UPLOAD);
    const std::span copy_span{&copy, 1};

    if constexpr (IS_IMAGE_UPLOAD) {
        texture_cache.PrepareImage(image_id, true, false);
        image->UploadMemory(buffer->Handle(), offset, copy_span);
    } else {
        const u32 block_bytes = BytesPerBlock(image->info.format);
        if (block_bytes == 0 || offset % block_bytes != 0 ||
            !buffer_cache.MarkObtainedBufferWritten(buffer_operand.address, buffer_size,
                                                   *buffer, offset)) {
            return false;
        }
        texture_cache.DownloadImageIntoBuffer(image, buffer->Handle(), offset, copy_span,
                                              buffer_operand.address, buffer_size);
    }
    return true;
}

bool AccelerateDMA::ImageToBuffer(const Tegra::DMA::ImageCopy& copy_info,
                                  const Tegra::DMA::ImageOperand& image_operand,
                                  const Tegra::DMA::BufferOperand& buffer_operand) {
    return DmaBufferImageCopy<false>(copy_info, buffer_operand, image_operand);
}

bool AccelerateDMA::BufferToImage(const Tegra::DMA::ImageCopy& copy_info,
                                  const Tegra::DMA::BufferOperand& buffer_operand,
                                  const Tegra::DMA::ImageOperand& image_operand) {
    return DmaBufferImageCopy<true>(copy_info, buffer_operand, image_operand);
}

void RasterizerVulkan::UpdateDynamicStates(const GraphicsPipeline* prepared_pipeline) {
    auto& regs = maxwell3d->regs;
    auto& flags = maxwell3d->dirty.flags;
    const auto topology = maxwell3d->draw_manager.draw_state.topology;
    const bool topology_changed = state_tracker.ChangePrimitiveTopology(topology);
    if (topology_changed) {
        flags[Dirty::DepthBiasEnable] = true;
        flags[Dirty::PrimitiveRestartEnable] = true;
    }

    UpdateViewportsState(regs);
    UpdateScissorsState(regs);
    UpdateDepthBias(regs);
    UpdateBlendConstants(regs);
    UpdateDepthBounds(regs);
    UpdateStencilFaces(regs);
    UpdateLineWidth(regs);

    if (device.IsExtExtendedDynamicStateSupported()) {
        UpdateCullMode(regs);
        UpdateDepthCompareOp(regs);
        UpdateFrontFace(regs);
        UpdateStencilOp(regs);
        if (state_tracker.TouchStateEnable()) {
            UpdateDepthBoundsTestEnable(regs);
            UpdateDepthTestEnable(regs);
            UpdateDepthWriteEnable(regs);
            UpdateStencilTestEnable(regs);
        }
        if (topology_changed) {
            scheduler.Record([topology_vk = MaxwellToVK::PrimitiveTopology(device, topology)](
                                 vk::CommandBuffer cmdbuf) {
                cmdbuf.SetPrimitiveTopologyEXT(topology_vk);
            });
        }
    }

    if (device.IsExtExtendedDynamicState2Supported()) {
        UpdatePrimitiveRestartEnable(regs);
        UpdateRasterizerDiscardEnable(regs);
        UpdateDepthBiasEnable(regs);
    }

    if (device.IsExtExtendedDynamicState2ExtrasSupported()) {
        UpdateLogicOp(regs);
    }

    if (device.IsExtExtendedDynamicState3EnablesSupported()) {
        using namespace Tegra::Engines;
        // The AMD host workaround depends on vertex formats as well as the
        // guest logic-op register. A vertex format change must rebind the
        // effective Vulkan state without overwriting the guest register.
        if (regs.logic_op.enable != 0 && flags[Dirty::VertexInput] &&
            (device.GetDriverID() == VkDriverIdKHR::VK_DRIVER_ID_AMD_OPEN_SOURCE ||
             device.GetDriverID() == VkDriverIdKHR::VK_DRIVER_ID_AMD_PROPRIETARY)) {
            flags[Dirty::LogicOpEnable] = true;
        }
        UpdateLogicOpEnable(regs);
        UpdateDepthClampEnable(regs);
        UpdateLineRasterizationMode(regs);
        UpdateLineStippleEnable(regs);
        UpdateConservativeRasterizationMode(regs);
        // A pipeline change alone raises no flag, but alpha-to-coverage and alpha-to-one depend on
        // it: compare the value this draw would record before the state update can skip them.
        if (prepared_pipeline != nullptr) {
            const auto& alpha = regs.anti_alias_alpha_control;
            state_tracker.MarkChangedAlphaStates(
                device.SupportsDynamicState3AlphaToCoverageEnable(),
                prepared_pipeline->SupportsAlphaToCoverage() && alpha.alpha_to_coverage != 0,
                device.SupportsDynamicState3AlphaToOneEnable(),
                prepared_pipeline->SupportsAlphaToOne() && alpha.alpha_to_one != 0);
        }
        UpdateAlphaToCoverageEnable(regs, prepared_pipeline);
        UpdateAlphaToOneEnable(regs, prepared_pipeline);
    }

    if (device.IsExtExtendedDynamicState3BlendingSupported()) {
        // prepared_pipeline is set only for a real guest draw. DrawTexture leaves it null,
        // so its raw blit keeps the full write mask and avoids a cold pipeline lookup.
        UpdateBlending(regs, prepared_pipeline);
    } else if (device.IsExtColorWriteEnableSupported()) {
        UpdateColorWriteEnable(regs);
    }

    if (device.IsExtVertexInputDynamicStateSupported()) {
#ifdef PS5_NATIVE
        // DrawTexture uses its own blit pipeline, not a guest graphics
        // pipeline. Do not translate a cold guest shader while holding the
        // texture-cache lock just to set unused vertex input state. The next
        // guest PrepareDraw has prepared_pipeline and will bind it normally.
        if (prepared_pipeline && prepared_pipeline->HasDynamicVertexInput()) {
            UpdateVertexInput(regs);
        }
#else
        if (auto* gp = prepared_pipeline ? prepared_pipeline : pipeline_cache.CurrentGraphicsPipeline();
            gp && gp->HasDynamicVertexInput()) {
            UpdateVertexInput(regs);
        }
#endif
    }
}

void RasterizerVulkan::HandleTransformFeedback() {
    static std::once_flag warn_unsupported;

    const auto& regs = maxwell3d->regs;
    if (!device.IsExtTransformFeedbackSupported()) {
        if (regs.transform_feedback_enabled != 0) {
            std::call_once(warn_unsupported, [&] {
                LOG_WARNING(Render_Vulkan, "Transform feedback requested by guest but VK_EXT_transform_feedback is unavailable; queries disabled");
            });
        } else {
            std::call_once(warn_unsupported, [&] {
                LOG_INFO(Render_Vulkan, "VK_EXT_transform_feedback not available on device");
            });
        }
        return;
    }
    query_cache.CounterEnable(VideoCommon::QueryType::StreamingByteCount,
                              regs.transform_feedback_enabled);
    if (regs.transform_feedback_enabled != 0) {
        // Log extension usage for transform feedback
        if (GPU::Logging::IsActive()) {
            GPU::Logging::GPULogger::GetInstance().LogExtensionUsage(
                "VK_EXT_transform_feedback", "HandleTransformFeedback");
        }
        UNIMPLEMENTED_IF(regs.IsShaderConfigEnabled(Maxwell::ShaderType::TessellationInit) ||
                         regs.IsShaderConfigEnabled(Maxwell::ShaderType::Tessellation));
    }
}

void RasterizerVulkan::UpdateViewportsState(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchViewports()) {
        return;
    }

    maxwell3d->dirty.flags[Dirty::Scissors] = true;

    if (!regs.viewport_scale_offset_enabled) {
        float x = static_cast<float>(regs.surface_clip.x);
        float y = static_cast<float>(regs.surface_clip.y);
        float width = (std::max)(1.0f, static_cast<float>(regs.surface_clip.width));
        float height = (std::max)(1.0f, static_cast<float>(regs.surface_clip.height));
        if (regs.window_origin.mode != Maxwell::WindowOrigin::Mode::UpperLeft) {
            y += height;
            height = -height;
        }
        VkViewport viewport{
            .x = x,
            .y = y,
            .width = width,
            .height = height,
            .minDepth = 0.0f,
            .maxDepth = 1.0f,
        };
        scheduler.Record([this, viewport](vk::CommandBuffer cmdbuf) {
            const u32 num_viewports = std::min<u32>(device.GetMaxViewports(), Maxwell::NumViewports);
            std::array<VkViewport, Maxwell::NumViewports> viewport_list{};
            viewport_list.fill(viewport);
            const vk::Span<VkViewport> viewports(viewport_list.data(), num_viewports);
            cmdbuf.SetViewport(0, viewports);
        });
        return;
    }
    const bool is_rescaling{texture_cache.IsRescaling()};
    const float scale = is_rescaling ? Settings::values.resolution_info.up_factor : 1.0f;
    const std::array viewport_list{
        GetViewportState(device, regs, 0, scale),  GetViewportState(device, regs, 1, scale),
        GetViewportState(device, regs, 2, scale),  GetViewportState(device, regs, 3, scale),
        GetViewportState(device, regs, 4, scale),  GetViewportState(device, regs, 5, scale),
        GetViewportState(device, regs, 6, scale),  GetViewportState(device, regs, 7, scale),
        GetViewportState(device, regs, 8, scale),  GetViewportState(device, regs, 9, scale),
        GetViewportState(device, regs, 10, scale), GetViewportState(device, regs, 11, scale),
        GetViewportState(device, regs, 12, scale), GetViewportState(device, regs, 13, scale),
        GetViewportState(device, regs, 14, scale), GetViewportState(device, regs, 15, scale),
    };
    scheduler.Record([this, viewport_list](vk::CommandBuffer cmdbuf) {
        const u32 num_viewports = std::min<u32>(device.GetMaxViewports(), Maxwell::NumViewports);
        const vk::Span<VkViewport> viewports(viewport_list.data(), num_viewports);
        cmdbuf.SetViewport(0, viewports);
    });
}

void RasterizerVulkan::UpdateScissorsState(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchScissors()) {
        return;
    }
    if (!regs.viewport_scale_offset_enabled) {
        u32 x = regs.surface_clip.x;
        u32 y = regs.surface_clip.y;
        u32 width = (std::max)(1u, static_cast<u32>(regs.surface_clip.width));
        u32 height = (std::max)(1u, static_cast<u32>(regs.surface_clip.height));
        if (regs.window_origin.mode != Maxwell::WindowOrigin::Mode::UpperLeft) {
            y = regs.surface_clip.height - (y + height);
        }
        VkRect2D scissor{};
        scissor.offset.x = static_cast<int32_t>(x);
        scissor.offset.y = static_cast<int32_t>(y);
        scissor.extent.width  = width;
        scissor.extent.height = height;
        scheduler.Record([this, scissor](vk::CommandBuffer cmdbuf) {
            const u32 num_scissors = std::min<u32>(device.GetMaxViewports(), Maxwell::NumViewports);
            std::array<VkRect2D, Maxwell::NumViewports> scissor_list{};
            scissor_list.fill(scissor);
            const vk::Span<VkRect2D> scissors(scissor_list.data(), num_scissors);
            cmdbuf.SetScissor(0, scissors);
        });
        return;
    }
    u32 up_scale = 1;
    u32 down_shift = 0;
    if (texture_cache.IsRescaling()) {
        up_scale = Settings::values.resolution_info.up_scale;
        down_shift = Settings::values.resolution_info.down_shift;
    }
    const std::array scissor_list{
        GetScissorState(regs, 0, up_scale, down_shift),
        GetScissorState(regs, 1, up_scale, down_shift),
        GetScissorState(regs, 2, up_scale, down_shift),
        GetScissorState(regs, 3, up_scale, down_shift),
        GetScissorState(regs, 4, up_scale, down_shift),
        GetScissorState(regs, 5, up_scale, down_shift),
        GetScissorState(regs, 6, up_scale, down_shift),
        GetScissorState(regs, 7, up_scale, down_shift),
        GetScissorState(regs, 8, up_scale, down_shift),
        GetScissorState(regs, 9, up_scale, down_shift),
        GetScissorState(regs, 10, up_scale, down_shift),
        GetScissorState(regs, 11, up_scale, down_shift),
        GetScissorState(regs, 12, up_scale, down_shift),
        GetScissorState(regs, 13, up_scale, down_shift),
        GetScissorState(regs, 14, up_scale, down_shift),
        GetScissorState(regs, 15, up_scale, down_shift),
    };
    scheduler.Record([this, scissor_list](vk::CommandBuffer cmdbuf) {
        const u32 num_scissors = std::min<u32>(device.GetMaxViewports(), Maxwell::NumViewports);
        const vk::Span<VkRect2D> scissors(scissor_list.data(), num_scissors);
        cmdbuf.SetScissor(0, scissors);
    });
}

void RasterizerVulkan::UpdateDepthBias(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchDepthBias()) {
        return;
    }
    float units = regs.depth_bias / 2.0f;
    const bool is_d24 = regs.zeta.format == Tegra::DepthFormat::Z24_UNORM_S8_UINT ||
                        regs.zeta.format == Tegra::DepthFormat::X8Z24_UNORM ||
                        regs.zeta.format == Tegra::DepthFormat::S8Z24_UNORM ||
                        regs.zeta.format == Tegra::DepthFormat::V8Z24_UNORM;

    if (is_d24 && !device.SupportsD24DepthBuffer()) {
        static constexpr const size_t length = sizeof(NEEDS_D24) / sizeof(NEEDS_D24[0]);

        static constexpr const u64* start = NEEDS_D24;
        static constexpr const u64* end = NEEDS_D24 + length;

        const u64* it = std::find(start, end, program_id);

        if (it != end) {
            // the base formulas can be obtained from here:
            //   https://docs.microsoft.com/en-us/windows/win32/direct3d11/d3d10-graphics-programming-guide-output-merger-stage-depth-bias
            const double rescale_factor =
                static_cast<double>(1ULL << (32 - 24)) / (static_cast<double>(0x1.ep+127));
            units = static_cast<float>(static_cast<double>(units) * rescale_factor);
        }
    }

    scheduler.Record([constant = units, clamp = regs.depth_bias_clamp,
                      factor = regs.slope_scale_depth_bias, this](vk::CommandBuffer cmdbuf) {
        if (device.IsExtDepthBiasControlSupported()) {
            static VkDepthBiasRepresentationInfoEXT bias_info{
                .sType = VK_STRUCTURE_TYPE_DEPTH_BIAS_REPRESENTATION_INFO_EXT,
                .pNext = nullptr,
                .depthBiasRepresentation =
                    VK_DEPTH_BIAS_REPRESENTATION_LEAST_REPRESENTABLE_VALUE_FORCE_UNORM_EXT,
                .depthBiasExact = VK_FALSE,
            };

            cmdbuf.SetDepthBias(constant, clamp, factor, &bias_info);
        } else {
            cmdbuf.SetDepthBias(constant, clamp, factor);
        }
    });
}

void RasterizerVulkan::UpdateBlendConstants(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchBlendConstants()) {
        return;
    }
    const std::array blend_color = {regs.blend_color.r, regs.blend_color.g, regs.blend_color.b,
                                    regs.blend_color.a};
    scheduler.Record(
        [blend_color](vk::CommandBuffer cmdbuf) { cmdbuf.SetBlendConstants(blend_color.data()); });
}

void RasterizerVulkan::UpdateDepthBounds(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchDepthBounds()) {
        return;
    }
    scheduler.Record([min = regs.depth_bounds[0], max = regs.depth_bounds[1]](
                         vk::CommandBuffer cmdbuf) { cmdbuf.SetDepthBounds(min, max); });
}

void RasterizerVulkan::UpdateStencilFaces(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchStencilProperties()) {
        return;
    }
    bool update_references = state_tracker.TouchStencilReference();
    bool update_write_mask = state_tracker.TouchStencilWriteMask();
    bool update_compare_masks = state_tracker.TouchStencilCompare();
    if (state_tracker.TouchStencilSide(regs.stencil_two_side_enable != 0)) {
        update_references = true;
        update_write_mask = true;
        update_compare_masks = true;
    }
    if (update_references) {
        [&]() {
            bool changed;
            if (regs.stencil_two_side_enable) {
                const bool front_changed =
                    state_tracker.CheckStencilReferenceFront(regs.stencil_front_ref);
                const bool back_changed =
                    state_tracker.CheckStencilReferenceBack(regs.stencil_back_ref);
                changed = front_changed || back_changed;
            } else {
                const bool front_changed =
                    state_tracker.CheckStencilReferenceFront(regs.stencil_front_ref);
                const bool back_changed =
                    state_tracker.CheckStencilReferenceBack(regs.stencil_front_ref);
                changed = front_changed || back_changed;
            }
            if (!changed) {
                return;
            }
            scheduler.Record([front_ref = regs.stencil_front_ref, back_ref = regs.stencil_back_ref,
                              two_sided = regs.stencil_two_side_enable](vk::CommandBuffer cmdbuf) {
                const bool set_back = two_sided && front_ref != back_ref;
                // Front face
                cmdbuf.SetStencilReference(set_back ? VK_STENCIL_FACE_FRONT_BIT
                                                    : VK_STENCIL_FACE_FRONT_AND_BACK,
                                           front_ref);
                if (set_back) {
                    cmdbuf.SetStencilReference(VK_STENCIL_FACE_BACK_BIT, back_ref);
                }
            });
        }();
    }
    if (update_write_mask) {
        [&]() {
            bool changed;
            if (regs.stencil_two_side_enable) {
                const bool front_changed =
                    state_tracker.CheckStencilWriteMaskFront(regs.stencil_front_mask);
                const bool back_changed =
                    state_tracker.CheckStencilWriteMaskBack(regs.stencil_back_mask);
                changed = front_changed || back_changed;
            } else {
                const bool front_changed =
                    state_tracker.CheckStencilWriteMaskFront(regs.stencil_front_mask);
                const bool back_changed =
                    state_tracker.CheckStencilWriteMaskBack(regs.stencil_front_mask);
                changed = front_changed || back_changed;
            }
            if (!changed) {
                return;
            }
            scheduler.Record([front_write_mask = regs.stencil_front_mask,
                              back_write_mask = regs.stencil_back_mask,
                              two_sided = regs.stencil_two_side_enable](vk::CommandBuffer cmdbuf) {
                const bool set_back = two_sided && front_write_mask != back_write_mask;
                // Front face
                cmdbuf.SetStencilWriteMask(set_back ? VK_STENCIL_FACE_FRONT_BIT
                                                    : VK_STENCIL_FACE_FRONT_AND_BACK,
                                           front_write_mask);
                if (set_back) {
                    cmdbuf.SetStencilWriteMask(VK_STENCIL_FACE_BACK_BIT, back_write_mask);
                }
            });
        }();
    }
    if (update_compare_masks) {
        [&]() {
            bool changed;
            if (regs.stencil_two_side_enable) {
                const bool front_changed =
                    state_tracker.CheckStencilCompareMaskFront(regs.stencil_front_func_mask);
                const bool back_changed =
                    state_tracker.CheckStencilCompareMaskBack(regs.stencil_back_func_mask);
                changed = front_changed || back_changed;
            } else {
                const bool front_changed =
                    state_tracker.CheckStencilCompareMaskFront(regs.stencil_front_func_mask);
                const bool back_changed =
                    state_tracker.CheckStencilCompareMaskBack(regs.stencil_front_func_mask);
                changed = front_changed || back_changed;
            }
            if (!changed) {
                return;
            }
            scheduler.Record([front_test_mask = regs.stencil_front_func_mask,
                              back_test_mask = regs.stencil_back_func_mask,
                              two_sided = regs.stencil_two_side_enable](vk::CommandBuffer cmdbuf) {
                const bool set_back = two_sided && front_test_mask != back_test_mask;
                // Front face
                cmdbuf.SetStencilCompareMask(set_back ? VK_STENCIL_FACE_FRONT_BIT
                                                      : VK_STENCIL_FACE_FRONT_AND_BACK,
                                             front_test_mask);
                if (set_back) {
                    cmdbuf.SetStencilCompareMask(VK_STENCIL_FACE_BACK_BIT, back_test_mask);
                }
            });
        }();
    }
    state_tracker.ClearStencilReset();
}

void RasterizerVulkan::UpdateLineWidth(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchLineWidth()) {
        return;
    }
    const float width =
        regs.line_anti_alias_enable ? regs.line_width_smooth : regs.line_width_aliased;
    scheduler.Record([width](vk::CommandBuffer cmdbuf) { cmdbuf.SetLineWidth(width); });
}

void RasterizerVulkan::UpdateCullMode(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchCullMode()) {
        return;
    }
    scheduler.Record([enabled = regs.gl_cull_test_enabled,
                      cull_face = regs.gl_cull_face](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetCullModeEXT(enabled ? MaxwellToVK::CullFace(cull_face) : VK_CULL_MODE_NONE);
    });
}

void RasterizerVulkan::UpdateDepthBoundsTestEnable(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchDepthBoundsTestEnable()) {
        return;
    }
    bool enabled = regs.depth_bounds_enable;
    if (enabled && !device.IsDepthBoundsSupported()) {
        LOG_WARNING(Render_Vulkan, "Depth bounds is enabled but not supported");
        enabled = false;
    }
    scheduler.Record([enable = enabled](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetDepthBoundsTestEnableEXT(enable);
    });
}

void RasterizerVulkan::UpdateDepthTestEnable(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchDepthTestEnable()) {
        return;
    }
    scheduler.Record([enable = regs.depth_test_enable](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetDepthTestEnableEXT(enable);
    });
}

void RasterizerVulkan::UpdateDepthWriteEnable(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchDepthWriteEnable()) {
        return;
    }
    scheduler.Record([enable = regs.depth_write_enabled](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetDepthWriteEnableEXT(enable);
    });
}

void RasterizerVulkan::UpdatePrimitiveRestartEnable(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchPrimitiveRestartEnable()) {
        return;
    }

    bool enable = regs.primitive_restart.enabled != 0;
    if (device.IsMoltenVK()) {
        enable = true;
    } else if (enable) {
        const auto topology = MaxwellToVK::PrimitiveTopology(device, maxwell3d->draw_manager.draw_state.topology);
        enable = IsPrimitiveRestartSupported(device, topology);
    }

    scheduler.Record([enable](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetPrimitiveRestartEnableEXT(enable);
    });
}

void RasterizerVulkan::UpdateRasterizerDiscardEnable(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchRasterizerDiscardEnable()) {
        return;
    }
    scheduler.Record([disable = regs.rasterize_enable](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetRasterizerDiscardEnableEXT(disable == 0);
    });
}

void RasterizerVulkan::UpdateConservativeRasterizationMode(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchConservativeRasterizationMode()) {
        return;
    }

    if (!device.SupportsDynamicState3ConservativeRasterizationMode()) {
        return;
    }

    scheduler.Record([enable = regs.conservative_raster_enable](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetConservativeRasterizationModeEXT(
            enable ? VK_CONSERVATIVE_RASTERIZATION_MODE_OVERESTIMATE_EXT
                   : VK_CONSERVATIVE_RASTERIZATION_MODE_DISABLED_EXT);
    });
}

void RasterizerVulkan::UpdateLineStippleEnable(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchLineStippleEnable()) {
        return;
    }

    if (!device.SupportsDynamicState3LineStippleEnable()) {
        return;
    }

    scheduler.Record([enable = regs.line_stipple_enable](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetLineStippleEnableEXT(enable);
    });
}

void RasterizerVulkan::UpdateLineRasterizationMode(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!device.IsExtLineRasterizationSupported()) {
        return;
    }
    if (!state_tracker.TouchLineRasterizationMode()) {
        return;
    }

    if (!device.SupportsDynamicState3LineRasterizationMode()) {
        static std::once_flag warn_missing_rect;
        std::call_once(warn_missing_rect, [] {
            LOG_WARNING(Render_Vulkan,
                        "Driver lacks rectangular line rasterization support; skipping dynamic "
                        "line state updates");
        });
        return;
    }

    const bool wants_smooth = regs.line_anti_alias_enable != 0;
    VkLineRasterizationModeEXT mode = VK_LINE_RASTERIZATION_MODE_RECTANGULAR_EXT;
    if (wants_smooth) {
        if (device.SupportsSmoothLines()) {
            mode = VK_LINE_RASTERIZATION_MODE_RECTANGULAR_SMOOTH_EXT;
        } else {
            static std::once_flag warn_missing_smooth;
            std::call_once(warn_missing_smooth, [] {
                LOG_WARNING(Render_Vulkan,
                            "Line anti-aliasing requested but smoothLines feature unavailable; "
                            "using rectangular rasterization");
            });
        }
    }
    scheduler.Record([mode](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetLineRasterizationModeEXT(mode);
    });
}

void RasterizerVulkan::UpdateDepthBiasEnable(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchDepthBiasEnable()) {
        return;
    }
    constexpr size_t POINT = 0;
    constexpr size_t LINE = 1;
    constexpr size_t POLYGON = 2;
    static constexpr std::array POLYGON_OFFSET_ENABLE_LUT = {
        POINT,   // Points
        LINE,    // Lines
        LINE,    // LineLoop
        LINE,    // LineStrip
        POLYGON, // Triangles
        POLYGON, // TriangleStrip
        POLYGON, // TriangleFan
        POLYGON, // Quads
        POLYGON, // QuadStrip
        POLYGON, // Polygon
        LINE,    // LinesAdjacency
        LINE,    // LineStripAdjacency
        POLYGON, // TrianglesAdjacency
        POLYGON, // TriangleStripAdjacency
        POLYGON, // Patches
    };
    const std::array enabled_lut{
        regs.polygon_offset_point_enable,
        regs.polygon_offset_line_enable,
        regs.polygon_offset_fill_enable,
    };
    const u32 topology_index = u32(maxwell3d->draw_manager.draw_state.topology);
    const u32 enable = enabled_lut[POLYGON_OFFSET_ENABLE_LUT[topology_index]];
    scheduler.Record([enable](vk::CommandBuffer cmdbuf) { cmdbuf.SetDepthBiasEnableEXT(enable != 0); });
}

void RasterizerVulkan::UpdateLogicOpEnable(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchLogicOpEnable()) {
        return;
    }
    if (!device.SupportsDynamicState3LogicOpEnable()) {
        return;
    }
    bool enable = regs.logic_op.enable != 0;
    if (enable &&
        (device.GetDriverID() == VkDriverIdKHR::VK_DRIVER_ID_AMD_OPEN_SOURCE ||
         device.GetDriverID() == VkDriverIdKHR::VK_DRIVER_ID_AMD_PROPRIETARY)) {
        // The existing AMD float-vertex workaround applies to Vulkan only.
        // Never mutate a Maxwell register: the guest can reuse its original
        // logic-op value on a later draw with a different vertex format.
        enable = !std::any_of(
            regs.vertex_attrib_format.begin(), regs.vertex_attrib_format.end(),
            [](const auto& attrib) {
                return attrib.type ==
                       Tegra::Engines::Maxwell3D::Regs::VertexAttribute::Type::Float;
            });
    }
    scheduler.Record([enable](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetLogicOpEnableEXT(enable);
    });
}

void RasterizerVulkan::UpdateDepthClampEnable(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchDepthClampEnable()) {
        return;
    }
    if (!device.SupportsDynamicState3DepthClampEnable()) {
        return;
    }
    const bool is_enabled =
        MaxwellDepthClampClip(regs, device.IsExtDepthClipEnableSupported()).clamp;
    scheduler.Record(
        [is_enabled](vk::CommandBuffer cmdbuf) { cmdbuf.SetDepthClampEnableEXT(is_enabled); });
}

void RasterizerVulkan::UpdateAlphaToCoverageEnable(Tegra::Engines::Maxwell3D::Regs& regs,
                                                   const GraphicsPipeline* prepared_pipeline) {
    // The value depends on the draw's pipeline as well as on the register, and is recorded only
    // when it differs from the value last recorded. DrawTexture passes no pipeline: it only
    // follows a register write, as before.
    const bool written = state_tracker.TouchAlphaToCoverageEnable();
    if (!device.SupportsDynamicState3AlphaToCoverageEnable() ||
        (prepared_pipeline == nullptr && !written)) {
        return;
    }
#ifdef PS5_NATIVE
    // Guest draws have already selected their pipeline; raw DrawTexture blits
    // must not translate an unrelated cold guest shader under texture lock.
    const GraphicsPipeline* const pipeline = prepared_pipeline;
#else
    const GraphicsPipeline* const pipeline =
        prepared_pipeline ? prepared_pipeline : pipeline_cache.CurrentGraphicsPipeline();
#endif
    const bool enable = pipeline != nullptr && pipeline->SupportsAlphaToCoverage() &&
                        regs.anti_alias_alpha_control.alpha_to_coverage != 0;
    if (!state_tracker.ChangeAlphaToCoverage(enable)) {
        return;
    }
    scheduler.Record([enable](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetAlphaToCoverageEnableEXT(enable ? VK_TRUE : VK_FALSE);
    });
}

void RasterizerVulkan::UpdateAlphaToOneEnable(Tegra::Engines::Maxwell3D::Regs& regs,
                                              const GraphicsPipeline* prepared_pipeline) {
    // As for alpha-to-coverage: compared with the value last recorded.
    const bool written = state_tracker.TouchAlphaToOneEnable();
    if (prepared_pipeline == nullptr && !written) {
        return;
    }
    if (!device.SupportsDynamicState3AlphaToOneEnable()) {
        static std::once_flag warn_alpha_to_one;
        std::call_once(warn_alpha_to_one, [] {
            LOG_WARNING(Render_Vulkan,
                        "Alpha-to-one is not supported on this device; forcing it disabled");
        });
        return;
    }
#ifdef PS5_NATIVE
    // Guest draws have already selected their pipeline; raw DrawTexture blits
    // must not translate an unrelated cold guest shader under texture lock.
    const GraphicsPipeline* const pipeline = prepared_pipeline;
#else
    const GraphicsPipeline* const pipeline =
        prepared_pipeline ? prepared_pipeline : pipeline_cache.CurrentGraphicsPipeline();
#endif
    const bool enable = pipeline != nullptr && pipeline->SupportsAlphaToOne() &&
                        regs.anti_alias_alpha_control.alpha_to_one != 0;
    if (!state_tracker.ChangeAlphaToOne(enable)) {
        return;
    }
    scheduler.Record([enable](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetAlphaToOneEnableEXT(enable ? VK_TRUE : VK_FALSE);
    });
}

void RasterizerVulkan::UpdateDepthCompareOp(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchDepthCompareOp()) {
        return;
    }
    scheduler.Record([func = regs.depth_test_func](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetDepthCompareOpEXT(MaxwellToVK::ComparisonOp(func));
    });
}

void RasterizerVulkan::UpdateFrontFace(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchFrontFace()) {
        return;
    }

    VkFrontFace front_face = MaxwellToVK::FrontFace(regs.gl_front_face);
    if (regs.window_origin.flip_y != 0) {
        front_face = front_face == VK_FRONT_FACE_CLOCKWISE ? VK_FRONT_FACE_COUNTER_CLOCKWISE
                                                           : VK_FRONT_FACE_CLOCKWISE;
    }
    scheduler.Record(
        [front_face](vk::CommandBuffer cmdbuf) { cmdbuf.SetFrontFaceEXT(front_face); });
}

void RasterizerVulkan::UpdateStencilOp(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchStencilOp()) {
        return;
    }
    const Maxwell::StencilOp::Op fail = regs.stencil_front_op.fail;
    const Maxwell::StencilOp::Op zfail = regs.stencil_front_op.zfail;
    const Maxwell::StencilOp::Op zpass = regs.stencil_front_op.zpass;
    const Maxwell::ComparisonOp compare = regs.stencil_front_op.func;
    if (regs.stencil_two_side_enable) {
        // Separate stencil op per face
        const Maxwell::StencilOp::Op back_fail = regs.stencil_back_op.fail;
        const Maxwell::StencilOp::Op back_zfail = regs.stencil_back_op.zfail;
        const Maxwell::StencilOp::Op back_zpass = regs.stencil_back_op.zpass;
        const Maxwell::ComparisonOp back_compare = regs.stencil_back_op.func;
        scheduler.Record([fail, zfail, zpass, compare, back_fail, back_zfail, back_zpass,
                          back_compare](vk::CommandBuffer cmdbuf) {
            cmdbuf.SetStencilOpEXT(VK_STENCIL_FACE_FRONT_BIT, MaxwellToVK::StencilOp(fail),
                                   MaxwellToVK::StencilOp(zpass), MaxwellToVK::StencilOp(zfail),
                                   MaxwellToVK::ComparisonOp(compare));
            cmdbuf.SetStencilOpEXT(VK_STENCIL_FACE_BACK_BIT, MaxwellToVK::StencilOp(back_fail),
                                   MaxwellToVK::StencilOp(back_zpass),
                                   MaxwellToVK::StencilOp(back_zfail),
                                   MaxwellToVK::ComparisonOp(back_compare));
        });
    } else {
        // Front face defines the stencil op of both faces
        scheduler.Record([fail, zfail, zpass, compare](vk::CommandBuffer cmdbuf) {
            cmdbuf.SetStencilOpEXT(VK_STENCIL_FACE_FRONT_AND_BACK, MaxwellToVK::StencilOp(fail),
                                   MaxwellToVK::StencilOp(zpass), MaxwellToVK::StencilOp(zfail),
                                   MaxwellToVK::ComparisonOp(compare));
        });
    }
}

void RasterizerVulkan::UpdateLogicOp(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchLogicOp()) {
        return;
    }
    const auto op_value = static_cast<u32>(regs.logic_op.op);
    auto op = op_value >= 0x1500 && op_value < 0x1510 ? static_cast<VkLogicOp>(op_value - 0x1500)
                                                      : VK_LOGIC_OP_NO_OP;
    scheduler.Record([op](vk::CommandBuffer cmdbuf) { cmdbuf.SetLogicOpEXT(op); });
}

void RasterizerVulkan::UpdateBlending(Tegra::Engines::Maxwell3D::Regs& regs,
                                      const GraphicsPipeline* pipeline) {
    const u32 color_output_mask = pipeline ? pipeline->ColorOutputMask() : ~0U;
    const bool color_output_changed = color_output_mask != last_color_output_mask;
    // Render-target format writes dirty the texture-cache attachment owner,
    // not BlendEnable. A format-only switch between integer and normalized
    // targets must still publish the correct Vulkan blend enable state.
    // Keep the eight-target format key identical to the validated NX2
    // upstream rasterizer; this path is shared by NS1 and NS2.
    u64 target_formats{};
    for (size_t index = 0; index < Maxwell::NumRenderTargets; ++index) {
        target_formats |= u64{static_cast<u32>(regs.rt[index].format)} << (index * 8);
    }
    bool integer_targets_changed = false;
    if (target_formats != last_target_formats) {
        last_target_formats = target_formats;
        u32 integer_targets{};
        for (size_t index = 0; index < Maxwell::NumRenderTargets; ++index) {
            if (regs.rt[index].format != Tegra::RenderTargetFormat::NONE &&
                IsPixelFormatInteger(VideoCore::Surface::PixelFormatFromRenderTargetFormat(
                    regs.rt[index].format))) {
                integer_targets |= u32{1} << index;
            }
        }
        integer_targets_changed = integer_targets != last_integer_targets;
        last_integer_targets = integer_targets;
    }
    if (!state_tracker.TouchBlending() && !color_output_changed &&
        !integer_targets_changed) {
        return;
    }

    if (state_tracker.TouchColorMask() || color_output_changed) {
        last_color_output_mask = color_output_mask;
        std::array<VkColorComponentFlags, Maxwell::NumRenderTargets> setup_masks{};
        for (size_t index = 0; index < Maxwell::NumRenderTargets; index++) {
            const auto& mask = regs.color_mask[regs.color_mask_common ? 0 : index];
            auto& current = setup_masks[index];
            if (mask.R) {
                current |= VK_COLOR_COMPONENT_R_BIT;
            }
            if (mask.G) {
                current |= VK_COLOR_COMPONENT_G_BIT;
            }
            if (mask.B) {
                current |= VK_COLOR_COMPONENT_B_BIT;
            }
            if (mask.A) {
                current |= VK_COLOR_COMPONENT_A_BIT;
            }
            current &= (color_output_mask >> (index * 4)) & 0xF;
        }
        scheduler.Record([setup_masks](vk::CommandBuffer cmdbuf) {
            cmdbuf.SetColorWriteMaskEXT(0, setup_masks);
        });
    }

    if (state_tracker.TouchBlendEnable() || integer_targets_changed) {
        std::array<VkBool32, Maxwell::NumRenderTargets> setup_enables{};
        for (size_t index = 0; index < Maxwell::NumRenderTargets; index++) {
            const bool is_integer = (last_integer_targets & (u32{1} << index)) != 0;
            setup_enables[index] =
                (!is_integer && regs.blend.enable[index] != 0) ? VK_TRUE : VK_FALSE;
        }
        scheduler.Record([setup_enables](vk::CommandBuffer cmdbuf) {
            cmdbuf.SetColorBlendEnableEXT(0, setup_enables);
        });
    }

    if (state_tracker.TouchBlendEquations()) {
        std::array<VkColorBlendEquationEXT, Maxwell::NumRenderTargets> setup_blends{};

        const auto blend_setup = [&](auto& host_blend, const auto& guest_blend) {
            host_blend.srcColorBlendFactor = MaxwellToVK::BlendFactor(guest_blend.color_source);
            host_blend.dstColorBlendFactor = MaxwellToVK::BlendFactor(guest_blend.color_dest);
            host_blend.colorBlendOp = MaxwellToVK::BlendEquation(guest_blend.color_op);
            host_blend.srcAlphaBlendFactor = MaxwellToVK::BlendFactor(guest_blend.alpha_source);
            host_blend.dstAlphaBlendFactor = MaxwellToVK::BlendFactor(guest_blend.alpha_dest);
            host_blend.alphaBlendOp = MaxwellToVK::BlendEquation(guest_blend.alpha_op);
        };

        // Single blend equation for all targets
        if (!regs.blend_per_target_enabled) {
            // Temporary workaround for games that use iterated blending
            if (regs.iterated_blend.enable && Settings::values.use_squashed_iterated_blend) {
                setup_blends[0].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
                setup_blends[0].dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                setup_blends[0].colorBlendOp = VK_BLEND_OP_ADD;
                setup_blends[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
                setup_blends[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
                setup_blends[0].alphaBlendOp = VK_BLEND_OP_ADD;
            } else {
                blend_setup(setup_blends[0], regs.blend);
            }

            // Copy first blend state to all other targets
            for (size_t index = 1; index < Maxwell::NumRenderTargets; index++) {
                setup_blends[index] = setup_blends[0];
            }
        } else {
            // Per-target blending
            for (size_t index = 0; index < Maxwell::NumRenderTargets; index++) {
                blend_setup(setup_blends[index], regs.blend_per_target[index]);
            }
        }

        scheduler.Record([setup_blends](vk::CommandBuffer cmdbuf) {
            cmdbuf.SetColorBlendEquationEXT(0, setup_blends);
        });
    }
}

void RasterizerVulkan::UpdateColorWriteEnable(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchColorMask()) {
        return;
    }
    std::array<VkBool32, Maxwell::NumRenderTargets> setup_enables{};
    for (size_t index = 0; index < Maxwell::NumRenderTargets; index++) {
        const auto& mask = regs.color_mask[regs.color_mask_common ? 0 : index];
        setup_enables[index] = (mask.R || mask.G || mask.B || mask.A) ? VK_TRUE : VK_FALSE;
    }
    scheduler.Record([setup_enables](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetColorWriteEnableEXT(setup_enables);
    });
}

void RasterizerVulkan::UpdateStencilTestEnable(Tegra::Engines::Maxwell3D::Regs& regs) {
    if (!state_tracker.TouchStencilTestEnable()) {
        return;
    }
    scheduler.Record([enable = regs.stencil_enable](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetStencilTestEnableEXT(enable);
    });
}

void RasterizerVulkan::UpdateVertexInput(Tegra::Engines::Maxwell3D::Regs& regs) {
    auto& dirty{maxwell3d->dirty.flags};
    const bool vertex_input_dirty = dirty[Dirty::VertexInput];
    const bool vertex_buffers_dirty = dirty[VideoCommon::Dirty::VertexBuffers];
    if (!vertex_input_dirty && !vertex_buffers_dirty) {
        return;
    }
    dirty[Dirty::VertexInput] = false;

    boost::container::static_vector<VkVertexInputBindingDescription2EXT, 32> bindings;
    boost::container::static_vector<VkVertexInputAttributeDescription2EXT, 32> attributes;

    const u32 max_attributes =
        static_cast<u32>(std::min<size_t>(Maxwell::NumVertexAttributes,
                                          device.GetMaxVertexInputAttributes()));
    const u32 max_bindings =
        static_cast<u32>(std::min<size_t>(Maxwell::NumVertexArrays,
                                          device.GetMaxVertexInputBindings()));


    for (u32 index = 0; index < max_attributes; ++index) {
        const Maxwell::VertexAttribute attribute{regs.vertex_attrib_format[index]};
        const u32 binding{attribute.buffer};
        if (attribute.constant || binding >= max_bindings) {
            continue;
        }
        attributes.push_back({
            .sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT,
            .pNext = nullptr,
            .location = index,
            .binding = binding,
            .format = MaxwellToVK::VertexFormat(device, attribute.type, attribute.size),
            .offset = attribute.offset,
        });
    }

    for (u32 binding = 0; binding < max_bindings; ++binding) {
        const auto& input_binding{regs.vertex_streams[binding]};
        const bool is_instanced{regs.vertex_stream_instances.IsInstancingEnabled(binding) &&
                                input_binding.frequency != 0};
        bindings.push_back({
            .sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT,
            .pNext = nullptr,
            .binding = binding,
            .stride = input_binding.stride,
            .inputRate = is_instanced ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX,
            .divisor = is_instanced ? input_binding.frequency : 1,
        });
    }

    for (size_t index = 0; index < Maxwell::NumVertexAttributes; ++index) {
        dirty[Dirty::VertexAttribute0 + index] = false;
    }
    for (size_t index = 0; index < Maxwell::NumVertexArrays; ++index) {
        dirty[Dirty::VertexBinding0 + index] = false;
    }

    scheduler.Record([bindings, attributes](vk::CommandBuffer cmdbuf) {
        cmdbuf.SetVertexInputEXT(bindings, attributes);
    });
}

void RasterizerVulkan::InitializeChannel(Tegra::Control::ChannelState& channel) {
    CreateChannel(channel);
    {
        std::scoped_lock lock{buffer_cache.mutex, texture_cache.mutex};
        texture_cache.CreateChannel(channel);
        buffer_cache.CreateChannel(channel);
    }
    pipeline_cache.CreateChannel(channel);
    query_cache.CreateChannel(channel);
    state_tracker.SetupTables(channel);
}

void RasterizerVulkan::BindChannel(Tegra::Control::ChannelState& channel) {
    const s32 channel_id = channel.bind_id;
    BindToChannel(channel_id);
    {
        std::scoped_lock lock{buffer_cache.mutex, texture_cache.mutex};
        texture_cache.BindToChannel(channel_id);
        buffer_cache.BindToChannel(channel_id);
    }
    pipeline_cache.BindToChannel(channel_id);
    query_cache.BindToChannel(channel_id);
    state_tracker.ChangeChannel(channel);
    state_tracker.InvalidateState();
}

void RasterizerVulkan::ReleaseChannel(s32 channel_id) {
    EraseChannel(channel_id);
    {
        std::scoped_lock lock{buffer_cache.mutex, texture_cache.mutex};
        texture_cache.EraseChannel(channel_id);
        buffer_cache.EraseChannel(channel_id);
    }
    pipeline_cache.EraseChannel(channel_id);
    query_cache.EraseChannel(channel_id);
}

} // namespace Vulkan
