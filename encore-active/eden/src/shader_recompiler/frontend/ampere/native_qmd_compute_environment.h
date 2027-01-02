// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Native Ampere QMD3 Compute metadata for the reviewed Maxwell/SPIR-V bridge.
// No Switch 1 Kepler launch-descriptor reinterpretation: those legacy fields
// truncate NS2 constant-buffer addresses above 40 bits and local memory sizes.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include "shader_recompiler/environment.h"
#include "shader_recompiler/shader_info.h"
#include "video_core/native_qmd.h"
#include "video_core/textures/texture.h"

namespace Shader::Ampere {

// The reader belongs to the currently authenticated GMMU/guest process.
// It MUST return false for an unmapped or partially mapped 32-bit word.
using NativeQmdRead = bool (*)(void* context, u64 gpu_addr,
                               void* destination, std::size_t bytes);

// A descriptor plan is NOT a GPU binding: the renderer must still validate
// the targets against the active GMMU and upload/couple Vulkan descriptors.
// The original per-resource layout and access direction are preserved.
struct NativeQmdUniformBinding {
    u32 qmd_index{};
    u64 gpu_address{};
    u32 bytes{};
};
struct NativeQmdStorageBinding {
    u64 gpu_address{};
    u32 bytes{};
    bool is_written{};
    bool known_size{};
    // A clean null SSBO descriptor (target and length words both zero).
    // Only the live-size-guarded atomic path may bind such a record, and
    // only when the compiled IR proves every access to the slot is guarded.
    bool null_record{};
    // Raw record words: a guest rewrite of an unknown descriptor must not
    // leave SameBufferBindings() true.
    u32 record_bytes{};
    u32 record_tag{};
};
// Descriptor words, NOT guest TIC/TSC table entries and NOT Vulkan image views.
// Keep Maxwell/Ampere interpretation outside this QMD CBUF reader.
enum class NativeQmdImageKind : std::uint8_t {
    TextureBuffer, ImageBuffer, SampledTexture, StorageImage
};
struct NativeQmdImageHandle {
    NativeQmdImageKind kind{};
    u32 primary_word{};
    u32 secondary_word{};
    u32 primary_shift{};
    u32 secondary_shift{};
    bool has_secondary{};
    bool is_written{};
    u32 literal_bits{};
    // A draw-time handle program already produced the final raw handle
    // word. It replaces the CBUF word/shift/literal machinery below.
    bool word_resolved{};
};
[[nodiscard]] inline std::optional<u32> NativeQmdResolvedImageWord(
    const NativeQmdImageHandle& handle) noexcept {
    if (handle.word_resolved) {
        if (handle.primary_shift != 0 || handle.has_secondary ||
            handle.literal_bits != 0)
            return std::nullopt;
        return handle.primary_word;
    }
    if (!Shader::ValidTextureHandleShift(handle.primary_shift) ||
        (handle.has_secondary &&
         !Shader::ValidTextureHandleShift(handle.secondary_shift)))
        return std::nullopt;
    const u64 primary = Shader::TransformTextureHandleWordWide(
        handle.primary_word, ~0U, handle.primary_shift);
    const u64 secondary = handle.has_secondary
        ? Shader::TransformTextureHandleWordWide(
              handle.secondary_word, ~0U, handle.secondary_shift)
        : 0;
    const u64 raw64 = primary | secondary | handle.literal_bits;
    if (raw64 > 0xffffffffU) return std::nullopt;
    return static_cast<u32>(raw64);
}
inline constexpr std::size_t kNativeQmdStorageSlots = Shader::Info::MAX_SSBOS;
// Upper bound on reflected QMD image handles per native compute dispatch
// (texel buffers, sampled/storage textures and images). This is a preflight
// allocation bound, not a Vulkan limit: the pipeline layout builder enforces
// the real device per-stage and per-set descriptor limits before creating a
// descriptor set. It matches the SPIR-V compiler's 1024-element descriptor
// array cap, so larger bindless layouts are no longer refused at 256.
inline constexpr std::size_t kNativeQmdMaxImageHandles = 1024;

// Optional diagnostic detail for BuildResourcePlan failures. Only filled when
// the caller passes a pointer; no behavior change for production callers.
struct NativeQmdPlanDiagnostic {
    const char* reason{"none"};
    u32 shader_mask{};
    u32 declared_mask{};
    u32 enabled_mask{};
    u32 bank{};
    u32 offset{};
    u32 cbuf_size{};
    u32 cbuf_used{};
    u32 cbuf_enabled{};
    u32 desc_index{};
    u32 desc_count{};
    u32 descriptor_count{};
    u32 storage_slots{};
    u32 image_slots{};
    u32 nvn_used{};
    u32 nvn_base{};
    u32 cbuf_indirect{};
    u32 uses_global{};
    u32 stores_global{};
    u32 routes_ok{};
    u32 has_uniform_bank{};
    u32 has_used_slot{};
    u32 known_size{};
    u32 is_written{};
    u32 unknown_index{0xffffffffU};
    u32 record_lo{};
    u32 record_hi{};
    u32 record_bytes{};
    u32 record_tag{};
    u32 unknown_lo{};
    u32 unknown_hi{};
    u32 unknown_bytes{};
    u32 unknown_tag{};
};

struct NativeQmdResourcePlan {
    std::vector<NativeQmdUniformBinding> uniform_buffers;
    std::vector<NativeQmdStorageBinding> storage_buffers;
    std::vector<NativeQmdImageHandle> image_handles;
    bool requires_tic_tsc{};
    bool requires_memory_layout{};
    bool uses_global_memory{};
    // Set ONLY after BuildResourcePlan authenticates the reflected NVN
    // global SSBO descriptors. A manually flipped global flag is not proof
    // of real SPIR-V/GMMU backing.
    bool global_layout_resolved{};
    // Bit i allows storage slot i to be a clean null record. The renderer
    // sets this ONLY from the compiler's IR proof that every access to the
    // slot is a runtime-guarded storage atomic; the emitted SPIR-V then
    // skips each access against the live zero CBUF size word.
    u64 null_storage_allowed{};

    // Enabled ONLY when the renderer proves the active GMMU uses Switch 2
    // native tiling. Native TICs reuse the legacy base-layer bit fields for
    // other header data, so capture/replay must ignore them exactly like
    // TextureViewHeader() does for the shared cache.
    bool native_tiling{};

    // This only validates the CPU-facing descriptor plan. The Vulkan owner
    // MUST still create/upload buffer objects, acquire image views, publish
    // the compute pipeline and fence the dispatch before reporting success.
    // Buffer descriptors originate from writable guest CBUF memory.
    // Compare the complete captured binding plan, not only its mapping:
    // a guest rewrite can keep both old and new GPU ranges resident.
    // No hashing/padding comparisons or allocations in this validation.
    [[nodiscard]] bool SameBufferBindings(const NativeQmdResourcePlan& other) const noexcept {
        if (requires_tic_tsc != other.requires_tic_tsc ||
            requires_memory_layout != other.requires_memory_layout ||
            uses_global_memory != other.uses_global_memory ||
            global_layout_resolved != other.global_layout_resolved ||
            uniform_buffers.size() != other.uniform_buffers.size() ||
            storage_buffers.size() != other.storage_buffers.size() ||
            image_handles.size() != other.image_handles.size())
            return false;
        for (std::size_t i = 0; i < uniform_buffers.size(); ++i) {
            const auto& a = uniform_buffers[i];
            const auto& b = other.uniform_buffers[i];
            if (a.qmd_index != b.qmd_index || a.gpu_address != b.gpu_address ||
                a.bytes != b.bytes)
                return false;
        }
        for (std::size_t i = 0; i < storage_buffers.size(); ++i) {
            const auto& a = storage_buffers[i];
            const auto& b = other.storage_buffers[i];
            if (a.gpu_address != b.gpu_address || a.bytes != b.bytes ||
                a.is_written != b.is_written || a.known_size != b.known_size ||
                a.null_record != b.null_record ||
                a.record_bytes != b.record_bytes || a.record_tag != b.record_tag)
                return false;
        }
        // The QMD image-handle words also live in mutable guest CBUFs.
        // A rewrite may reuse every mapped buffer address while selecting
        // unrelated TIC/TSC indices, texture types or write permissions.
        // No hash, padding comparison, allocation or cache publication.
        for (std::size_t i = 0; i < image_handles.size(); ++i) {
            const auto& a = image_handles[i];
            const auto& b = other.image_handles[i];
            if (a.kind != b.kind || a.primary_word != b.primary_word ||
                a.secondary_word != b.secondary_word ||
                a.primary_shift != b.primary_shift ||
                a.secondary_shift != b.secondary_shift ||
                a.has_secondary != b.has_secondary ||
                a.is_written != b.is_written || a.literal_bits != b.literal_bits ||
                a.word_resolved != b.word_resolved)
                return false;
        }
        return true;
    }

    // A zero-length SSBO record is admissible only when the compiler proved
    // every IR access to that slot is guarded by the live CBUF length word.
    // That word is zero, so the emitted SPIR-V skips every load, store and
    // runtime-offset atomic. NVN can keep a non-zero base (observed DKB 0x20)
    // on such a record; it is never dereferenced and staging binds the
    // dedicated zero-filled null storage buffer instead.
    [[nodiscard]] bool StorageNullAllowed(std::size_t index) const noexcept {
        if (index >= storage_buffers.size() || index >= 64 ||
            ((null_storage_allowed >> index) & 1U) == 0)
            return false;
        const auto& storage = storage_buffers[index];
        return !storage.known_size && storage.bytes == 0 &&
               storage.record_bytes == 0;
    }

    // Images still require a real pinned TextureCache owner. Unknown
    // SSBO lengths remain unsupported; indirect CBUFs require genuine QMD3 banks. Global memory is
    // admitted ONLY through the reflected, bounded SSBO layout below.
    [[nodiscard]] bool HasResolvedGpuBufferBindings() const noexcept {
        if ((requires_memory_layout && null_storage_allowed == 0) ||
            (uses_global_memory &&
             (!global_layout_resolved || requires_memory_layout ||
              storage_buffers.empty())))
            return false;
        // Zero is the unmapped/null guest buffer sentinel. Shader CBUFs
        // are required real bindings, not optional descriptors: never
        // delegate a zero address to a permissive mapping callback.
        // A detached/forged plan must obey the same real eight-bank,
        // 64-KiB CBUF ABI as BuildResourcePlan and the Vulkan owner.
        // Reject duplicate slots before any GMMU probe or descriptor bind.
        if (uniform_buffers.size() > 8 || storage_buffers.size() > kNativeQmdStorageSlots ||
            image_handles.size() > kNativeQmdMaxImageHandles)
            return false;
        u32 seen_cbuf_banks{};
        for (const auto& cbuf : uniform_buffers) {
            if (!cbuf.gpu_address || !cbuf.bytes || cbuf.bytes > 0x10000U ||
                cbuf.qmd_index >= 8 ||
                (seen_cbuf_banks & (u32{1} << cbuf.qmd_index)))
                return false;
            seen_cbuf_banks |= u32{1} << cbuf.qmd_index;
        }
        for (std::size_t i = 0; i < storage_buffers.size(); ++i) {
            if (StorageNullAllowed(i)) continue;
            const auto& storage = storage_buffers[i];
            if (!storage.known_size || !storage.bytes || !storage.gpu_address ||
                storage.null_record)
                return false;
        }
        return true;
    }

    [[nodiscard]] bool HasResolvedBufferBindings() const noexcept {
        return !requires_tic_tsc && HasResolvedGpuBufferBindings();
    }

    template <typename IsMapped>
    [[nodiscard]] bool ValidateGpuBufferMappings(IsMapped&& mapped) const {
        if (!HasResolvedGpuBufferBindings()) return false;
        constexpr u64 gpu_limit = u64{1} << 49;
        try {
            for (const auto& cbuf : uniform_buffers) {
                if (cbuf.gpu_address >= gpu_limit ||
                    cbuf.bytes > gpu_limit - cbuf.gpu_address ||
                    !mapped(cbuf.gpu_address, cbuf.bytes))
                    return false;
            }
            for (std::size_t i = 0; i < storage_buffers.size(); ++i) {
                if (StorageNullAllowed(i)) continue;
                const auto& storage = storage_buffers[i];
                if (storage.gpu_address >= gpu_limit ||
                    storage.bytes > gpu_limit - storage.gpu_address ||
                    !mapped(storage.gpu_address, storage.bytes))
                    return false;
            }
        } catch (...) {
            // A sparse GMMU unmap or failed CPU-backed span lookup must not
            // escape the native Compute pusher. No descriptor is admitted.
            return false;
        }
        return true;
    }

    // The already-published Vulkan BufferCache path is intentionally
    // buffer-only. Do not let this refactor turn an image shader into a
    // successful dispatch before the shared TextureCache owns its views.
    template <typename IsMapped>
    [[nodiscard]] bool ValidateGpuMappings(IsMapped&& mapped) const {
        return !requires_tic_tsc &&
               ValidateGpuBufferMappings(std::forward<IsMapped>(mapped));
    }

    // Renderer handoff for the Vulkan BufferCache owner. First preflight
    // EVERY GMMU span; then bind in descriptor-layout order (CBUFs before
    // SSBOs, as ComputePipeline::Configure does). On any refusal discard all
    // staged bindings. No Vulkan command is submitted here, and the caller
    // must recheck the engine epoch before committing/scheduling the QMD.
    template <typename IsMapped, typename BindUniform, typename BindStorage,
              typename Rollback>
    [[nodiscard]] bool StageVulkanBufferBindings(
        IsMapped&& mapped, BindUniform&& bind_uniform,
        BindStorage&& bind_storage, Rollback&& rollback,
        bool image_descriptors_fence_owned = false) const {
        // The original buffer-only policy remains strict. An image shader
        // may stage its independent CBUF/SSBO spans only after the renderer
        // presents real pinned TextureCache image/sampler descriptors.
        // An authenticated GMMU callback may throw while pinning a guest
        // span (e.g. sparse unmap or failed host-memory allocation). Such a
        // failure happens BEFORE any Vulkan descriptor is staged, so return
        // refusal without calling rollback on resources we do not own yet.
        // Keep the existing one-shot rollback for subsequent bind failures.
        bool mappings_valid{};
        try {
            mappings_valid = image_descriptors_fence_owned
                                 ? ValidateGpuBufferMappings(mapped)
                                 : ValidateGpuMappings(mapped);
        } catch (...) {
            return false;
        }
        if (!mappings_valid) return false;
        bool staged{};
        // Rollback is a one-shot operation. A failing cleanup callback must
        // never be re-entered by this function's exception handler, since
        // descriptor owners may already have been released by its first call.
        const auto rollback_once = [&] {
            if (!staged) return;
            staged = false;
            rollback();
        };
        try {
            u32 descriptor_index{};
            for (const auto& cbuf : uniform_buffers) {
                staged = true;
                if (!bind_uniform(descriptor_index++, cbuf.qmd_index,
                                  cbuf.gpu_address, cbuf.bytes)) {
                    rollback_once();
                    return false;
                }
            }
            descriptor_index = 0;
            std::size_t storage_index{};
            for (const auto& storage : storage_buffers) {
                const bool null_storage = StorageNullAllowed(storage_index++);
                staged = true;
                if (!bind_storage(descriptor_index++,
                                  null_storage ? 0 : storage.gpu_address,
                                  null_storage ? 0U : storage.bytes,
                                  storage.is_written)) {
                    rollback_once();
                    return false;
                }
            }
            return true;
        } catch (...) {
            // A rollback failure is still a failed staging transaction.
            // It must not trigger a second release of the same descriptors.
            try {
                rollback_once();
            } catch (...) {
            }
            return false;
        }
    }
};

// Native global load/store lowering is already implemented by the shared
// SPIR-V backend as a scan of reflected NVN SSBOs. Admit only the subset
// whose flattened descriptor layout matches that backend exactly:
//   * a known-size buffer for every reflected slot;
//   * no descriptor arrays (the backend indexes descriptors, not elements);
//   * at least one NVN-used slot, all among the 16 representable indices;
//   * base addresses aligned as the backend masks them to the host SSBO
//     offset alignment. An unaligned base would address DIFFERENT memory
//     in SPIR-V than the Vulkan BufferCache binding.
// No guest title IDs, synthetic buffers or inferred allocation lengths.
[[nodiscard]] inline bool NativeQmdGlobalMemoryLayoutMatches(
    const Shader::Info& info, const NativeQmdResourcePlan& plan,
    u64 host_ssbo_alignment) noexcept {
    if (plan.uses_global_memory !=
        (info.uses_global_memory || info.stores_global_memory))
        return false;
    if (!plan.uses_global_memory) return true;
    // Write-only NVN global shaders have stores_global_memory set but no
    // global loads. Their output still needs a real writable, known-size
    // SSBO; rejecting them here made valid Ampere store pipelines fail
    // before the Vulkan binder could submit any work.
    if (!(info.uses_global_memory || info.stores_global_memory) ||
        !host_ssbo_alignment ||
        (host_ssbo_alignment & (host_ssbo_alignment - 1)) ||
        info.storage_buffers_descriptors.empty() ||
        info.storage_buffers_descriptors.size() != plan.storage_buffers.size() ||
        plan.requires_memory_layout)
        return false;
    // Authenticate the full guest slot mask and any direct QMD3 records,
    // not the ordinal position of the compact reflection vector. Reject
    // missing or duplicate routes.
    if (!Shader::HasCompleteNativeQmdStorageRoutes(info))
        return false;
    u32 reflected_banks{};
    for (const auto& cbuf : plan.uniform_buffers) {
        if (!cbuf.gpu_address || !cbuf.bytes || cbuf.bytes > 0x10000U ||
            cbuf.qmd_index >= 8 ||
            (reflected_banks & (u32{1} << cbuf.qmd_index)))
            return false;
        reflected_banks |= u32{1} << cbuf.qmd_index;
    }
    for (const auto& storage : plan.storage_buffers)
        if (!storage.known_size || !storage.bytes || !storage.gpu_address)
            return false;
    bool has_used_slot = false;
    for (u32 i = 0; i < info.storage_buffers_descriptors.size(); ++i) {
        const auto& descriptor = info.storage_buffers_descriptors[i];
        if (descriptor.count != 1) return false;
        const bool nvn_used = Shader::IsNvnStorageBufferUsed(info, descriptor);
        const bool direct = Shader::IsDirectNativeQmdStorageBinding(info, i);
        if (!nvn_used && !direct) return false;
        // The SPIR-V backend indexes the address as U32x2 at offset / 8,
        // but reads the length as U32 at offset / 4 + 2. A +4 offset
        // makes those reads come from DIFFERENT guest records even when
        // the native QMD reader accepted the 16-byte descriptor.
        if ((descriptor.cbuf_offset & 7U) ||
            descriptor.cbuf_offset > 0x10000U - 16U) return false;
        // The SPIR-V global load/store helper directly loads its address
        // and size from cbufs[descriptor.cbuf_index]. A QMD bank that was
        // not reflected into a real uniform binding would generate an
        // invalid SPIR-V pointer even with a mapped storage target.
        bool has_uniform_bank = false;
        for (const auto& cbuf : plan.uniform_buffers)
            if (cbuf.qmd_index == descriptor.cbuf_index &&
                descriptor.cbuf_offset + 16U <= cbuf.bytes)
                has_uniform_bank = true;
        if (!has_uniform_bank) return false;
        has_used_slot = true;
        const auto& storage = plan.storage_buffers[i];
        // Global stores can target any NVN-used descriptor at runtime.
        // The shared BufferCache must mark every such binding writable,
        // otherwise Vulkan writes would never be downloaded to guest RAM.
        if (!storage.known_size || !storage.bytes ||
            !storage.gpu_address ||
            (storage.gpu_address % host_ssbo_alignment) ||
            (info.stores_global_memory && !storage.is_written))
            return false;
    }
    return has_used_slot;
}

// Match the original Vulkan ComputePipeline::Configure image flattening:
// texture buffers, image buffers, sampled textures, then storage images.
// Require every QMD image handle to correspond to a reflected SPIR-V slot,
// preserving access direction and count; never silently reorder or truncate.
[[nodiscard]] inline bool NativeQmdImageLayoutMatches(
    const Shader::Info& info, const NativeQmdResourcePlan& plan) {
    if (plan.image_handles.size() > kNativeQmdMaxImageHandles ||
        plan.requires_tic_tsc != !plan.image_handles.empty())
        return false;
    std::size_t position{};
    const auto matches = [&](const auto& descriptions,
                             NativeQmdImageKind expected) {
        for (const auto& desc : descriptions) {
            if (!desc.count || desc.count > plan.image_handles.size() - position)
                return false;
            bool writable{};
            using Descriptor = std::remove_cvref_t<decltype(desc)>;
            if constexpr (std::is_same_v<Descriptor, Shader::ImageBufferDescriptor> ||
                          std::is_same_v<Descriptor, Shader::ImageDescriptor>)
                writable = desc.is_written;
            for (u32 i = 0; i < desc.count; ++i) {
                const auto& handle = plan.image_handles[position++];
                if (handle.kind != expected || handle.is_written != writable)
                    return false;
            }
        }
        return true;
    };
    return matches(info.texture_buffer_descriptors,
                   NativeQmdImageKind::TextureBuffer) &&
           matches(info.image_buffer_descriptors,
                   NativeQmdImageKind::ImageBuffer) &&
           matches(info.texture_descriptors,
                   NativeQmdImageKind::SampledTexture) &&
           matches(info.image_descriptors,
                   NativeQmdImageKind::StorageImage) &&
           position == plan.image_handles.size();
}

// Actual GPU retirement, independent of guest fence callback policy.
// GenericFenceManager::SignalFence may call its callback synchronously;
// SyncOperation instead runs only when the pending operations fence is
// retired. Always submit the recorded Vulkan work first and wait its exact
// timeline tick inside the deferred operation. The shared owner stays alive
// through the end of the wait even if the guest fence is stubbed.
template <typename Scheduler, typename FenceManager, typename Owner>
void RetainNativeComputeUntilGpuTick(Scheduler& scheduler,
                                     FenceManager& fences,
                                     std::shared_ptr<Owner> owner) {
    // Keep an independent reference until registration succeeds. If a
    // std::function allocation or guest-fence submission throws after the
    // Vulkan work was submitted, the registration lambda may be destroyed
    // before the GPU finishes. The fallback waits that exact submitted tick.
    auto emergency_owner = owner;
    u64 tick{};
    try {
        tick = scheduler.Flush();
    } catch (...) {
        // A failed Flush can occur AFTER queuing callbacks which capture
        // ComputePipeline*. Without a timeline tick, the normal fence
        // registration cannot retain that owner. Drain outstanding commands
        // before the emergency shared_ptr leaves scope. Keep the original
        // failure and let the renderer's fatal GPU policy handle a broken
        // scheduler; never pretend this dispatch succeeded.
        try { scheduler.Finish(); } catch (...) {}
        throw;
    }
    try {
        fences.SyncOperation([owner = std::move(owner), tick,
                              gpu_scheduler = &scheduler] {
            // This callback owns image/view/sampler and pipeline handles.
            // A failed timeline Wait must not release those live GPU owners
            // before a full drain. This failure can happen during deferred
            // retirement too, not only during callback registration.
            try {
                gpu_scheduler->Wait(tick);
            } catch (...) {
                gpu_scheduler->Finish();
            }
            static_cast<void>(owner);
        });
        fences.SignalReference();
    } catch (...) {
        // A callback-registration failure occurs AFTER Vulkan work has
        // been flushed. If waiting on its ticket throws, drain the pending
        // scheduler before releasing the emergency pipeline reference.
        // Otherwise a failed fence setup can destroy a live GPU owner.
        try {
            scheduler.Wait(tick);
        } catch (...) {
            scheduler.Finish();
        }
        static_cast<void>(emergency_owner);
        throw;
    }
}

// Match the u32 guest descriptor length and TextureCache::IsImageSizeSupported()
// byte domain. An artificial 256 MiB cap rejected valid storage buffers and
// mipmapped 8K textures without protecting any narrower arithmetic step.
inline constexpr u64 kNativeQmdMaxContiguousBytes = 0xffffffffULL;

// Shared NS2 GMMU preflight for real guest buffers and texture image spans.
// GpuToCpuAddress(addr, size) in the older memory manager merely searches for
// ANY mapped page, not full coverage. Check all 4 KiB boundaries and the
// final byte, including physical contiguity. Do not truncate 49-bit VAs.
template <typename Map>
[[nodiscard]] bool NativeQmdContiguousGpuSpanAddress(
    u64 gpu_addr, u64 bytes, Map&& map, u64* cpu_addr) {
    if (cpu_addr) *cpu_addr = 0;
    constexpr u64 gpu_limit = u64{1} << 49;
    if (!bytes || bytes > kNativeQmdMaxContiguousBytes || !gpu_addr ||
        gpu_addr >= gpu_limit || bytes > gpu_limit - gpu_addr)
        return false;
    // A sparse GMMU unmap or host-side memory failure can invalidate a
    // mapping between the first and last checked pages. Refuse the image
    // span without publishing any TextureCache view or leaking exceptions
    // into the render worker. All address/overflow checks above still run.
    try {
        const auto start = map(gpu_addr);
        if (!start || *start > ~u64{0} - bytes) return false;
        for (u64 delta = 4096 - (gpu_addr & 4095U); delta < bytes; delta += 4096) {
            const auto page = map(gpu_addr + delta);
            if (!page || *page != *start + delta) return false;
        }
        const auto last = map(gpu_addr + bytes - 1);
        if (!last || *last != *start + bytes - 1) return false;
        if (cpu_addr) *cpu_addr = *start;
        return true;
    } catch (...) {
        return false;
    }
}

template <typename Map>
[[nodiscard]] bool NativeQmdContiguousGpuSpan(u64 gpu_addr, u64 bytes,
                                               Map&& map) {
    return NativeQmdContiguousGpuSpanAddress(
        gpu_addr, bytes, std::forward<Map>(map), nullptr);
}

// TextureCache uploads guest images through the page-walking MemoryManager
// reader and tracks non-contiguous images as sparse segments. Native compute
// images therefore require complete 49-bit GMMU coverage, not a single
// physically contiguous allocation. Every 4 KiB page and the final byte must
// still map; buffers and texels keep the stricter contiguous guard.
template <typename Map>
[[nodiscard]] bool NativeQmdMappedGpuSpanAddress(
    u64 gpu_addr, u64 bytes, Map&& map, u64* cpu_addr = nullptr) {
    if (cpu_addr) *cpu_addr = 0;
    constexpr u64 gpu_limit = u64{1} << 49;
    if (!bytes || bytes > kNativeQmdMaxContiguousBytes || !gpu_addr ||
        gpu_addr >= gpu_limit || bytes > gpu_limit - gpu_addr)
        return false;
    try {
        const auto start = map(gpu_addr);
        if (!start) return false;
        for (u64 delta = 4096 - (gpu_addr & 4095U); delta < bytes; delta += 4096) {
            if (!map(gpu_addr + delta)) return false;
        }
        if (!map(gpu_addr + bytes - 1)) return false;
        if (cpu_addr) *cpu_addr = *start;
        return true;
    } catch (...) {
        return false;
    }
}

template <typename Map>
[[nodiscard]] bool NativeQmdMappedGpuSpan(u64 gpu_addr, u64 bytes, Map&& map) {
    return NativeQmdMappedGpuSpanAddress(
        gpu_addr, bytes, std::forward<Map>(map), nullptr);
}

// Per-dispatch cache for the O(bytes / 4 KiB) GMMU page walk. One dispatch
// validates the same CBUF/SSBO/TIC backing in admission, ConfigureNative,
// post-staging and write-commit. Cache exact (gpu_addr, bytes) tuples in
// bounded storage so a 4 GiB span is walked once per phase, never once per
// descriptor or helper call. Every hit still rechecks the first page against
// the live mapper (O(1)); clear the cache before the locked write-commit
// phase so that phase always proves the complete span afresh.
class NativeQmdContiguousSpanCache final {
public:
    // One entry per distinct CBUF/SSBO/texel/image span plus room for the
    // packed-R16 peer span, so a full admissible dispatch still walks each
    // span once per phase after the image-handle cap was raised.
    static constexpr std::size_t kMaxEntries =
        kNativeQmdMaxImageHandles + kNativeQmdStorageSlots + 64;
    static_assert(kMaxEntries >=
                  kNativeQmdMaxImageHandles + kNativeQmdStorageSlots + 9);
    struct Entry {
        u64 gpu_addr{};
        u64 bytes{};
        u64 cpu_addr{};
        bool valid{};
    };
    std::array<Entry, kMaxEntries> entries{};
    std::array<Entry, kMaxEntries> mapped_entries{};
    std::size_t count{};
    std::size_t mapped_count{};

    void Clear() noexcept {
        count = 0;
        mapped_count = 0;
    }

    template <typename Map>
    [[nodiscard]] bool Validate(u64 gpu_addr, u64 bytes, Map&& map,
                                u64* cpu_addr = nullptr) {
        if (cpu_addr) *cpu_addr = 0;
        try {
            for (std::size_t i = 0; i < count; ++i) {
                auto& entry = entries[i];
                if (entry.gpu_addr != gpu_addr || entry.bytes != bytes)
                    continue;
                if (entry.valid) {
                    // Detect a same-VA first-page remap between stages even
                    // when the cached interior pages remain contiguous.
                    const auto live = map(gpu_addr);
                    if (!live || *live != entry.cpu_addr) {
                        entry.valid = false;
                        return false;
                    }
                }
                if (cpu_addr && entry.valid) *cpu_addr = entry.cpu_addr;
                return entry.valid;
            }
            u64 cpu{};
            const bool valid = NativeQmdContiguousGpuSpanAddress(
                gpu_addr, bytes, map, &cpu);
            if (count < entries.size())
                entries[count++] = {gpu_addr, bytes, cpu, valid};
            if (cpu_addr && valid) *cpu_addr = cpu;
            return valid;
        } catch (...) {
            return false;
        }
    }

    template <typename Map>
    [[nodiscard]] bool ValidateMapped(u64 gpu_addr, u64 bytes, Map&& map,
                                      u64* cpu_addr = nullptr) {
        if (cpu_addr) *cpu_addr = 0;
        try {
            for (std::size_t i = 0; i < mapped_count; ++i) {
                auto& entry = mapped_entries[i];
                if (entry.gpu_addr != gpu_addr || entry.bytes != bytes)
                    continue;
                if (entry.valid) {
                    const auto live = map(gpu_addr);
                    if (!live || *live != entry.cpu_addr) {
                        entry.valid = false;
                        return false;
                    }
                }
                if (cpu_addr && entry.valid) *cpu_addr = entry.cpu_addr;
                return entry.valid;
            }
            u64 cpu{};
            const bool valid = NativeQmdMappedGpuSpanAddress(
                gpu_addr, bytes, map, &cpu);
            if (mapped_count < mapped_entries.size())
                mapped_entries[mapped_count++] = {gpu_addr, bytes, cpu, valid};
            if (cpu_addr && valid) *cpu_addr = cpu;
            return valid;
        } catch (...) {
            return false;
        }
    }
};

// A guest can remap QMD CBUF or SSBO GPU VAs without rewriting any of the
// descriptor words. ConfigureNative would then bind the old Vulkan BufferCache
// allocation while a post-staging mapping-only check incorrectly succeeds.
// Preserve exact physical backing for every bounded reflected buffer. Fixed
// capacity avoids heap failure and never changes Maxwell/NS1 ownership.
struct NativeQmdPhysicalBufferSnapshot final {
    struct Mapping {
        u64 guest_gpu{};
        u64 guest_cpu{};
        u32 bytes{};
    };
    std::array<Mapping, 8 + kNativeQmdStorageSlots> bound{};
    std::size_t count{};
    bool captured{};

    template <typename Map>
    [[nodiscard]] bool Capture(const NativeQmdResourcePlan& plan, Map&& map,
                               NativeQmdContiguousSpanCache* cache = nullptr) {
        captured = false;
        count = 0;
        if (!plan.HasResolvedGpuBufferBindings() ||
            plan.uniform_buffers.size() + plan.storage_buffers.size() > bound.size())
            return false;
        try {
            const auto validate = [&](u64 address, u32 bytes, u64* cpu) {
                if (cache) return cache->Validate(address, bytes, map, cpu);
                return NativeQmdContiguousGpuSpanAddress(address, bytes, map, cpu);
            };
            const auto bind = [&](u64 address, u32 bytes) {
                if (count >= bound.size()) return false;
                u64 cpu{};
                if (!validate(address, bytes, &cpu)) return false;
                bound[count++] = {address, cpu, bytes};
                return true;
            };
            for (const auto& uniform : plan.uniform_buffers)
                if (!bind(uniform.gpu_address, uniform.bytes)) {
                    count = 0;
                    return false;
                }
            for (std::size_t i = 0; i < plan.storage_buffers.size(); ++i) {
                if (plan.StorageNullAllowed(i)) continue;
                const auto& storage = plan.storage_buffers[i];
                if (!bind(storage.gpu_address, storage.bytes)) {
                    count = 0;
                    return false;
                }
            }
        } catch (...) {
            count = 0;
            return false;
        }
        captured = true;
        return true;
    }

    template <typename Map>
    [[nodiscard]] bool Matches(const NativeQmdResourcePlan& plan, Map&& map,
                               NativeQmdContiguousSpanCache* cache = nullptr) const {
        if (!captured || !plan.HasResolvedGpuBufferBindings())
            return false;
        std::size_t expected{plan.uniform_buffers.size()};
        for (std::size_t i = 0; i < plan.storage_buffers.size(); ++i)
            if (!plan.StorageNullAllowed(i)) ++expected;
        if (expected != count) return false;
        try {
            const auto validate = [&](u64 address, u32 bytes, u64* cpu) {
                if (cache) return cache->Validate(address, bytes, map, cpu);
                return NativeQmdContiguousGpuSpanAddress(address, bytes, map, cpu);
            };
            std::size_t pos{};
            const auto same = [&](u64 address, u32 bytes) {
                if (pos >= count) return false;
                const auto& original = bound[pos++];
                if (address != original.guest_gpu || bytes != original.bytes)
                    return false;
                u64 cpu{};
                if (!validate(address, bytes, &cpu)) return false;
                return cpu == original.guest_cpu;
            };
            for (const auto& uniform : plan.uniform_buffers)
                if (!same(uniform.gpu_address, uniform.bytes)) return false;
            for (std::size_t i = 0; i < plan.storage_buffers.size(); ++i) {
                if (plan.StorageNullAllowed(i)) continue;
                const auto& storage = plan.storage_buffers[i];
                if (!same(storage.gpu_address, storage.bytes)) return false;
            }
            return pos == count;
        } catch (...) {
            return false;
        }
    }
};

// Check a multi-dimensional guest texture budget without overflowing u64.
// TIC 1D buffers can expose 32-bit widths, and a malformed layered descriptor
// can otherwise wrap an unchecked width*height*depth*layers product.
[[nodiscard]] constexpr bool NativeQmdWithinTexelBudget(
    u64 width, u64 height, u64 depth, u64 layers, u64 budget) noexcept {
    if (!budget) return false;
    for (const u64 dim : std::array<u64, 4>{width, height, depth, layers}) {
        if (!dim || dim > budget) return false;
        budget /= dim;
    }
    return true;
}

// The memory manager's CalculateGuestSizeInBytes returns u32 and multiplies
// layer stride, pitch and buffer width without overflow checks. Reject raw
// TIC image extents that exceed the u32 Vulkan/GMMU admission budget BEFORE
// doing those narrower multiplications. For a block-linear single-layer
// image the caller supplies its minimum level-zero byte count; it must
// separately check the computed guest size against that lower bound.
[[nodiscard]] constexpr bool NativeQmdWithinByteBudget(
    u64 width_blocks, u64 height_blocks, u64 depth, u64 layers,
    u64 bytes_per_block) noexcept {
    return bytes_per_block &&
           NativeQmdWithinTexelBudget(
               width_blocks, height_blocks, depth, layers,
               kNativeQmdMaxContiguousBytes / bytes_per_block);
}

// Conservative lower bound for EVERY tiled mip level, not only level zero.
// ImageInfo/CalculateLevelOffset still accumulate u32 GOB-aligned sizes.
// A smaller wrapped value cannot authenticate a larger native allocation.
// This checks only layout arithmetic: no image slot or Vulkan handle is created.
[[nodiscard]] constexpr bool NativeQmdMipChainMinimumBytes(
    u64 width, u64 height, u64 depth, u64 layers, u32 levels,
    u64 block_width, u64 block_height, u64 bytes_per_block,
    u64& minimum) noexcept {
    minimum = 0;
    if (!width || !height || !depth || !layers ||
        !levels || levels > 32 || !block_width || !block_height || !bytes_per_block)
        return false;
    for (u32 level = 0; level < levels; ++level) {
        const u64 blocks_x = width / block_width + (width % block_width != 0);
        const u64 blocks_y = height / block_height + (height % block_height != 0);
        if (!NativeQmdWithinByteBudget(
                blocks_x, blocks_y, depth, layers, bytes_per_block))
            return false;
        const u64 level_bytes = blocks_x * blocks_y * depth * layers * bytes_per_block;
        if (level_bytes > kNativeQmdMaxContiguousBytes - minimum)
            return false;
        minimum += level_bytes;
        width = width > 1 ? width >> 1 : 1;
        height = height > 1 ? height >> 1 : 1;
        depth = depth > 1 ? depth >> 1 : 1;
    }
    return true;
}

// Native-tiled (Switch 2) TICs reuse the legacy base-layer bit fields for
// other header data. TextureViewHeader() clears them before ImageInfo();
// the native compute admission policy must apply the identical view before
// it counts layers or rejects a 3D base layer.
inline void NativeQmdClearTicBaseLayer(Tegra::Texture::TICEntry& tic) {
    tic.layer_base_0_2.Assign(0);
    tic.layer_base_3_7.Assign(0);
    tic.layer_base_8_10.Assign(0);
}

// An unbound TIC has no guest base address. Native binding maps it to the
// shared Vulkan null image and null sampler descriptor; no TextureCache
// image, GMMU span or guest backing is created or dereferenced.
[[nodiscard]] inline bool NativeQmdTicIsNull(
    const Tegra::Texture::TICEntry& tic) noexcept {
    return tic.Address() == 0;
}

// ImageInfo multiplies width/height by NumSamplesX/Y for multisampled TICs.
// Keep the amplified sample-texel product inside the same 64M budget as
// Msaa1x1 so u32 ImageInfo size math cannot wrap, without rejecting 2x/4x/8x
// images that fit once their real sample count is accounted for.
[[nodiscard]] constexpr u64 NativeQmdMsaaTexelBudget(
    Tegra::Texture::MsaaMode mode) noexcept {
    using Tegra::Texture::MsaaMode;
    constexpr u64 kBase = 64ULL * 1024 * 1024;
    switch (mode) {
    case MsaaMode::Msaa2x1:
    case MsaaMode::Msaa2x1_D3D:
        return kBase / 2;
    case MsaaMode::Msaa2x2:
    case MsaaMode::Msaa2x2_VC4:
    case MsaaMode::Msaa2x2_VC12:
        return kBase / 4;
    case MsaaMode::Msaa4x2:
    case MsaaMode::Msaa4x2_D3D:
    case MsaaMode::Msaa4x2_VC8:
    case MsaaMode::Msaa4x2_VC24:
        return kBase / 8;
    case MsaaMode::Msaa4x4:
        return kBase / 16;
    default:
        return kBase;
    }
}

// First failing NativeQmdTicLayoutSupported predicate, for bounded
// diagnostics only. Mirror the exact predicate order of the admission
// function below; this helper never admits or rejects anything itself.
[[nodiscard]] inline const char* NativeQmdTicLayoutFailureReason(
    const Tegra::Texture::TICEntry& tic) {
    using Tegra::Texture::MsaaMode;
    using Tegra::Texture::TextureType;
    if (static_cast<u32>(tic.header_version.Value()) >
        static_cast<u32>(Tegra::Texture::TICHeaderVersion::BlockLinearColorKey))
        return "header";
    if (static_cast<u32>(tic.texture_type.Value()) >
        static_cast<u32>(TextureType::TextureCubeArray))
        return "type";
    if (!tic.Address() || tic.Address() >= (u64{1} << 49)) return "address";
    // A sparse TIC is still admissible when the native GMMU admission gate
    // proves one complete contiguous CPU-backed span for the whole image.
    if (!tic.Width() || !tic.Height() || !tic.Depth()) return "extent";
    if (tic.res_min_mip_level > tic.res_max_mip_level ||
        tic.res_max_mip_level > tic.max_mip_level)
        return "mips";
    if (tic.IsBuffer() != (tic.texture_type == TextureType::Texture1DBuffer))
        return "buffer_type";
    const auto type = static_cast<u32>(tic.texture_type.Value());
    if (((type == static_cast<u32>(TextureType::Texture2D) ||
          type == static_cast<u32>(TextureType::Texture2DNoMipmap) ||
          type == static_cast<u32>(TextureType::TextureCubemap)) &&
         tic.Depth() != 1) ||
        (type == static_cast<u32>(TextureType::Texture3D) && tic.BaseLayer() != 0))
        return "depth_base";
    if (tic.IsPitchLinear() &&
        ((type != static_cast<u32>(TextureType::Texture2D) &&
          type != static_cast<u32>(TextureType::Texture2DNoMipmap)) ||
         !tic.pitch_high.Value() ||
         u64{tic.pitch_high.Value()} * 32U * tic.Height() > ~u32{0}))
        return "pitch";
    const auto sample_mode = tic.msaa_mode.Value();
    switch (sample_mode) {
    case MsaaMode::Msaa1x1:
    case MsaaMode::Msaa2x1:
    case MsaaMode::Msaa2x2:
    case MsaaMode::Msaa4x2:
    case MsaaMode::Msaa4x2_D3D:
    case MsaaMode::Msaa2x1_D3D:
    case MsaaMode::Msaa4x4:
    case MsaaMode::Msaa2x2_VC4:
    case MsaaMode::Msaa2x2_VC12:
    case MsaaMode::Msaa4x2_VC8:
    case MsaaMode::Msaa4x2_VC24:
        break;
    default:
        return "msaa";
    }
    const u64 budget = NativeQmdMsaaTexelBudget(sample_mode);
    const u64 base_layer = tic.BaseLayer();
    const u64 depth = tic.Depth();
    const u64 layers = [&]() -> u64 {
        switch (tic.texture_type.Value()) {
        case TextureType::Texture1D:
        case TextureType::Texture1DArray:
        case TextureType::Texture2DArray:
            return base_layer + depth;
        case TextureType::Texture2D:
        case TextureType::Texture2DNoMipmap:
            return base_layer + 1;
        case TextureType::TextureCubemap:
            return base_layer + 6;
        case TextureType::TextureCubeArray:
            return base_layer + depth * 6;
        case TextureType::Texture3D:
        case TextureType::Texture1DBuffer:
            return 1;
        default:
            return 0;
        }
    }();
    const bool one_dimensional =
        type == static_cast<u32>(TextureType::Texture1D) ||
        type == static_cast<u32>(TextureType::Texture1DArray) ||
        type == static_cast<u32>(TextureType::Texture1DBuffer);
    const u64 image_height = one_dimensional ? 1 : tic.Height();
    const u64 image_depth =
        type == static_cast<u32>(TextureType::Texture3D) ? depth : 1;
    if (!NativeQmdWithinTexelBudget(
            tic.Width(), image_height, image_depth, layers, budget))
        return "texel_budget";
    return "ok";
}

// The raw guest TIC policy is shared by both initial capture and later
// typed replay. A forged replay must never skip the image-size/MSAA guards:
// neither step creates a Vulkan image, but both can hand metadata to one
// common TextureCache owner. Keep this single admission policy in sync.
[[nodiscard]] inline bool NativeQmdTicLayoutSupported(
    const Tegra::Texture::TICEntry& tic) {
            if (static_cast<u32>(tic.header_version.Value()) >
                    static_cast<u32>(Tegra::Texture::TICHeaderVersion::BlockLinearColorKey) ||
                static_cast<u32>(tic.texture_type.Value()) >
                    static_cast<u32>(Tegra::Texture::TextureType::TextureCubeArray) ||
                !tic.Address() || tic.Address() >= (u64{1} << 49) ||
                !tic.Width() || !tic.Height() || !tic.Depth() ||
                tic.res_min_mip_level > tic.res_max_mip_level ||
                tic.res_max_mip_level > tic.max_mip_level ||
                (tic.IsBuffer() != (tic.texture_type == Tegra::Texture::TextureType::Texture1DBuffer)))
                return false;
            const auto type = static_cast<u32>(tic.texture_type.Value());
            if (((type == static_cast<u32>(Tegra::Texture::TextureType::Texture2D) ||
                   type == static_cast<u32>(Tegra::Texture::TextureType::Texture2DNoMipmap) ||
                   type == static_cast<u32>(Tegra::Texture::TextureType::TextureCubemap)) &&
                  tic.Depth() != 1) ||
                (type == static_cast<u32>(Tegra::Texture::TextureType::Texture3D) &&
                 tic.BaseLayer() != 0))
                return false;
            // ImageInfo asserts when a pitch-linear TIC is not a 2D image;
            // its Vulkan cache owner cannot represent that guest layout.
            // A zero row pitch would also manufacture a zero-sized backing.
            // Reject both before ImageInfo is constructed by the renderer.
            if (tic.IsPitchLinear() &&
                ((type != static_cast<u32>(Tegra::Texture::TextureType::Texture2D) &&
                  type != static_cast<u32>(Tegra::Texture::TextureType::Texture2DNoMipmap)) ||
                 !tic.pitch_high.Value() ||
                 u64{tic.pitch_high.Value()} * 32U * tic.Height() > ~u32{0}))
                return false;
            // Prevent ImageInfo's u32 size calculations from wrapping on a
            // huge guest allocation, before reaching the shared cache.
            // Keep u32 ImageInfo size math below overflow, including
            // amplified MSAA allocations, until native texture lifetime is
            // proven. Refuse unrecognized MSAA modes rather than sending
            // them to MaxwellToVK::MsaaMode's fallback assertion.
            const auto sample_mode = tic.msaa_mode.Value();
            using Tegra::Texture::MsaaMode;
            switch (sample_mode) {
            case MsaaMode::Msaa1x1:
            case MsaaMode::Msaa2x1:
            case MsaaMode::Msaa2x2:
            case MsaaMode::Msaa4x2:
            case MsaaMode::Msaa4x2_D3D:
            case MsaaMode::Msaa2x1_D3D:
            case MsaaMode::Msaa4x4:
            case MsaaMode::Msaa2x2_VC4:
            case MsaaMode::Msaa2x2_VC12:
            case MsaaMode::Msaa4x2_VC8:
            case MsaaMode::Msaa4x2_VC24:
                break;
            default:
                return false;
            }
            const u64 budget = NativeQmdMsaaTexelBudget(sample_mode);
            // Match ImageInfo::ImageInfo(TICEntry) dimensions exactly:
            // arrays put TIC Depth in the layer count, 3D puts it in the
            // image depth, and 1D/buffer images have height 1. Counting both
            // TIC Depth and array layers would wrongly reject valid views.
            using Tegra::Texture::TextureType;
            const u64 base_layer = tic.BaseLayer();
            const u64 depth = tic.Depth();
            const u64 layers = [&]() -> u64 {
                switch (tic.texture_type.Value()) {
                case TextureType::Texture1D:
                case TextureType::Texture1DArray:
                case TextureType::Texture2DArray:
                    return base_layer + depth;
                case TextureType::Texture2D:
                case TextureType::Texture2DNoMipmap:
                    return base_layer + 1;
                case TextureType::TextureCubemap:
                    return base_layer + 6;
                case TextureType::TextureCubeArray:
                    return base_layer + depth * 6;
                case TextureType::Texture3D:
                case TextureType::Texture1DBuffer:
                    return 1;
                default:
                    return 0;
                }
            }();
            const bool one_dimensional =
                type == static_cast<u32>(TextureType::Texture1D) ||
                type == static_cast<u32>(TextureType::Texture1DArray) ||
                type == static_cast<u32>(TextureType::Texture1DBuffer);
            const u64 image_height = one_dimensional ? 1 : tic.Height();
            const u64 image_depth =
                type == static_cast<u32>(TextureType::Texture3D) ? depth : 1;
            if (!NativeQmdWithinTexelBudget(
                    tic.Width(), image_height, image_depth, layers, budget))
                return false;

    return true;
}

// Decode a sampler only after complete 32-byte TSC capture. The shared
// Vulkan sampler creator asserts on unrecognized filter/reduction values;
// reject malformed guest records instead of creating partial GPU objects.
[[nodiscard]] constexpr bool NativeQmdSamplerSupported(
    const Tegra::Texture::TSCEntry& sampler) noexcept {
    using namespace Tegra::Texture;
    const auto filter_ok = [](TextureFilter value) {
        return value == TextureFilter::Nearest || value == TextureFilter::Linear;
    };
    const auto mip_ok = [](TextureMipmapFilter value) {
        return value == TextureMipmapFilter::None ||
               value == TextureMipmapFilter::Nearest ||
               value == TextureMipmapFilter::Linear;
    };
    const auto reduction = sampler.reduction_filter.Value();
    // Vulkan's VkSamplerCreateInfo requires minLod <= maxLod. The shared
    // sampler owner uses these raw clamps whenever mipmapping is enabled;
    // reject an inverted guest range before it reaches vkCreateSampler.
    // With mipmapping disabled the owner intentionally uses fixed LODs.
    if (sampler.mipmap_filter.Value() != TextureMipmapFilter::None &&
        sampler.min_lod_clamp.Value() > sampler.max_lod_clamp.Value())
        return false;
    // MaxwellToVK::Sampler::WrapMode marks MirrorOnceBorder unimplemented.
    // Its fallback is not an authentic guest sampler interpretation.
    const auto wrap_ok = [](WrapMode value) {
        return value != WrapMode::MirrorOnceBorder;
    };
    return wrap_ok(sampler.wrap_u.Value()) &&
           wrap_ok(sampler.wrap_v.Value()) &&
           wrap_ok(sampler.wrap_p.Value()) &&
           filter_ok(sampler.mag_filter.Value()) &&
           filter_ok(sampler.min_filter.Value()) &&
           mip_ok(sampler.mipmap_filter.Value()) &&
           (reduction == SamplerReduction::WeightedAverage ||
            reduction == SamplerReduction::Min ||
            reduction == SamplerReduction::Max);
}

// First failing NativeQmdSamplerSupported predicate, for bounded
// diagnostics only. Mirrors the predicate above and never admits anything.
[[nodiscard]] inline const char* NativeQmdSamplerFailureReason(
    const Tegra::Texture::TSCEntry& sampler) noexcept {
    using namespace Tegra::Texture;
    const auto filter_ok = [](TextureFilter value) {
        return value == TextureFilter::Nearest || value == TextureFilter::Linear;
    };
    const auto mip_ok = [](TextureMipmapFilter value) {
        return value == TextureMipmapFilter::None ||
               value == TextureMipmapFilter::Nearest ||
               value == TextureMipmapFilter::Linear;
    };
    if (sampler.mipmap_filter.Value() != TextureMipmapFilter::None &&
        sampler.min_lod_clamp.Value() > sampler.max_lod_clamp.Value())
        return "lod";
    const auto wrap_ok = [](WrapMode value) {
        return value != WrapMode::MirrorOnceBorder;
    };
    if (!wrap_ok(sampler.wrap_u.Value()) || !wrap_ok(sampler.wrap_v.Value()) ||
        !wrap_ok(sampler.wrap_p.Value()))
        return "wrap";
    if (!filter_ok(sampler.mag_filter.Value()) ||
        !filter_ok(sampler.min_filter.Value()))
        return "filter";
    if (!mip_ok(sampler.mipmap_filter.Value())) return "mip";
    const auto reduction = sampler.reduction_filter.Value();
    if (reduction != SamplerReduction::WeightedAverage &&
        reduction != SamplerReduction::Min && reduction != SamplerReduction::Max)
        return "reduction";
    return "ok";
}

// P2.2: an authenticated GPU channel owns the TIC/TSC table registers.
// Capture actual 32-byte guest entries through the channel's checked GMMU
// reader; never interpret a CBUF handle as an image or sampler by itself.
// No Vulkan descriptors, cache allocations or guest writes occur here.
struct NativeQmdImageTableRecord {
    NativeQmdImageKind kind{};
    u32 raw_handle{};
    u32 tic_index{};
    u32 tsc_index{};
    bool has_sampler{};
    bool is_written{};
    std::array<u32, 8> tic_words{};
    std::array<u32, 8> tsc_words{};
};
// Immutable, typed guest descriptors after CaptureAdmissible. These are
// metadata ONLY: no live TextureCache slot, VkImageView, VkSampler or GPU
// lifetime is acquired by decoding a snapshot.
struct NativeQmdTypedTextureRecord {
    NativeQmdImageKind kind{};
    u32 tic_index{};
    u32 tsc_index{};
    bool is_written{};
    Tegra::Texture::TICEntry tic{};
    std::optional<Tegra::Texture::TSCEntry> sampler{};
};
// Reflected SPIR-V image dimensions must agree with the exact guest TIC
// decoded for this QMD. The native shader metadata reader uses this mapping;
// a changed image type must not silently bind an unrelated cache view.
[[nodiscard]] inline bool NativeQmdTicMatchesShaderType(
    Shader::TextureType reflected, const Tegra::Texture::TICEntry& tic) {
    using Shader::TextureType;
    const auto type = tic.texture_type.Value();
    switch (reflected) {
    case TextureType::Color1D:
        return type == Tegra::Texture::TextureType::Texture1D;
    case TextureType::ColorArray1D:
        return type == Tegra::Texture::TextureType::Texture1DArray;
    case TextureType::Color2D:
    case TextureType::Color2DRect:
        // TEX/SULD/SUST reflection spells 2D images Color2D even when the
        // TIC clears normalized_coords (Rect), and the shared SPIR-V
        // backend maps both spellings to the same 2D Vulkan image view.
        // texture_pass already reads the TIC normalized_coords bit for its
        // rect-coordinate patching, so that bit must not reject a matching
        // 2D TIC here. Byte-addressed stores keep their own exact check.
        // A 2D-array TIC with Depth()==1 is viewed as a single 2D layer by
        // MakeView (layerCount=1); binding a Color2D shader image to it is
        // valid and was observed in NS2 (R16_FLOAT program 114cc69f00).
        return type == Tegra::Texture::TextureType::Texture2D ||
               type == Tegra::Texture::TextureType::Texture2DNoMipmap ||
               (type == Tegra::Texture::TextureType::Texture2DArray &&
                tic.Depth() == 1);
    case TextureType::ColorArray2D:
        return type == Tegra::Texture::TextureType::Texture2DArray;
    case TextureType::Color3D:
        return type == Tegra::Texture::TextureType::Texture3D;
    case TextureType::ColorCube:
        return type == Tegra::Texture::TextureType::TextureCubemap;
    case TextureType::ColorArrayCube:
        return type == Tegra::Texture::TextureType::TextureCubeArray;
    case TextureType::Buffer:
        return type == Tegra::Texture::TextureType::Texture1DBuffer;
    default:
        return false;
    }
}

// The eight explicitly typed storage formats in the shared SPIR-V ABI
// must agree with the actual guest TIC format AND signed channel types.
// An incorrect but dimension-compatible image would otherwise bind with
// the wrong storage format. Typeless shaders retain their separate runtime
// format policy; this helper does not publish Vulkan descriptors.
// Explicitly typed storage views create a VkImageView with the shader's
// chosen Vulkan format (R8/R16/R32/R32G32/R32G32B32A32, signed or unsigned).
// Vulkan view-compatibility classes allow the integer view over any uniform
// same-component-width guest format, including R32_SINT/R32_FLOAT for
// R32_UINT and R16_FLOAT/UNORM for R16_UINT. R32_UINT also accepts uniform
// R32_SINT because signed SUATOM/SURED always reflect R32_UINT. Every key in
// format_lookup_table.cpp is Hash(format, kind), so all four TIC channel
// types must be equal; a mixed TIC decodes to A8B8G8R8_UNORM instead.
[[nodiscard]] inline bool NativeQmdStorageImageFormatMatches(
    Shader::ImageFormat expected, const Tegra::Texture::TICEntry& tic) {
    using Tegra::Texture::ComponentType;
    using Tegra::Texture::TextureFormat;
    const auto uniform_channels = [&](TextureFormat format) {
        return tic.format.Value() == format &&
               tic.r_type.Value() == tic.g_type.Value() &&
               tic.g_type.Value() == tic.b_type.Value() &&
               tic.b_type.Value() == tic.a_type.Value();
    };
    const auto uniform_are = [&](TextureFormat format, ComponentType kind) {
        return uniform_channels(format) && tic.r_type.Value() == kind;
    };
    switch (expected) {
    case Shader::ImageFormat::Typeless:
        return true;
    default:
        break;
    }
    // sRGB guest formats are not integer view-class aliases; Typeless
    // storage above keeps its existing integer-category check.
    if (tic.srgb_conversion) return false;
    switch (expected) {
    case Shader::ImageFormat::R8_UINT:
    case Shader::ImageFormat::R8_SINT:
        return uniform_are(TextureFormat::R8, ComponentType::UINT) ||
               uniform_are(TextureFormat::R8, ComponentType::SINT) ||
               uniform_are(TextureFormat::R8, ComponentType::UNORM) ||
               uniform_are(TextureFormat::R8, ComponentType::SNORM);
    case Shader::ImageFormat::R16_UINT:
    case Shader::ImageFormat::R16_SINT:
        return uniform_are(TextureFormat::R16, ComponentType::UINT) ||
               uniform_are(TextureFormat::R16, ComponentType::SINT) ||
               uniform_are(TextureFormat::R16, ComponentType::FLOAT) ||
               uniform_are(TextureFormat::R16, ComponentType::UNORM) ||
               uniform_are(TextureFormat::R16, ComponentType::SNORM);
    case Shader::ImageFormat::R32_UINT:
        return uniform_are(TextureFormat::R32, ComponentType::UINT) ||
               uniform_are(TextureFormat::R32, ComponentType::SINT) ||
               uniform_are(TextureFormat::R32, ComponentType::FLOAT);
    case Shader::ImageFormat::R32G32_UINT:
        return uniform_are(TextureFormat::R32G32, ComponentType::UINT) ||
               uniform_are(TextureFormat::R32G32, ComponentType::SINT) ||
               uniform_are(TextureFormat::R32G32, ComponentType::FLOAT);
    case Shader::ImageFormat::R32G32B32A32_UINT:
        return uniform_are(TextureFormat::R32G32B32A32, ComponentType::UINT) ||
               uniform_are(TextureFormat::R32G32B32A32, ComponentType::SINT) ||
               uniform_are(TextureFormat::R32G32B32A32, ComponentType::FLOAT);
    default:
        return false;
    }
}

// The reflected integer category follows the shared format lookup table
// and IsPixelFormatInteger(), not r_type alone: Z24S8/G24R8 use
// r_type=UINT but decode to the depth/stencil surface S8_UINT_D24_UNORM,
// any sRGB/unknown TIC format falls back to a non-integer format, and a
// uniform-format key only matches when all four TIC channel types equal
// the same UINT/SINT kind. A mixed TIC decodes to A8B8G8R8_UNORM.
[[nodiscard]] inline bool NativeQmdTicPixelFormatIsInteger(
    const Tegra::Texture::TICEntry& tic) {
    using Tegra::Texture::ComponentType;
    using Tegra::Texture::TextureFormat;
    if (tic.srgb_conversion) return false;
    const auto kind = tic.r_type.Value();
    if (kind != ComponentType::UINT && kind != ComponentType::SINT)
        return false;
    if (tic.g_type.Value() != kind || tic.b_type.Value() != kind ||
        tic.a_type.Value() != kind)
        return false;
    switch (tic.format.Value()) {
    case TextureFormat::A8B8G8R8:
    case TextureFormat::R8:
    case TextureFormat::G8R8:
    case TextureFormat::R16G16B16A16:
    case TextureFormat::R16G16:
    case TextureFormat::R16:
    case TextureFormat::R32G32B32A32:
    case TextureFormat::R32G32:
    case TextureFormat::R32:
        return true;
    case TextureFormat::A2B10G10R10:
        return kind == ComponentType::UINT;
    default:
        return false;
    }
}

// Byte-addressed B32 SUST writes the physical bits of one 32-bit color texel.
// The SPIR-V storage view is R32ui even when the guest TIC is float/normalized.
// Match the exact linear TIC keys of format_lookup_table.cpp; its generic
// fallback is not evidence that an unknown guest format is a valid alias.
[[nodiscard]] inline bool NativeQmdByteAddressedB32TicMatches(
    const Shader::ImageDescriptor& desc, const Tegra::Texture::TICEntry& tic,
    bool allow_packed_r16 = false) {
    using Tegra::Texture::ComponentType;
    using Tegra::Texture::TextureFormat;
    using Tegra::Texture::TextureType;
    const auto kind = tic.r_type.Value();
    const auto type = tic.texture_type.Value();
    if (!desc.is_byte_addressed || !desc.is_integer || !desc.is_written || desc.is_read ||
        desc.count != 1 || desc.type != Shader::TextureType::Color2D ||
        desc.format != Shader::ImageFormat::R32_UINT || tic.srgb_conversion ||
        (type != TextureType::Texture2D && type != TextureType::Texture2DNoMipmap) ||
        tic.g_type.Value() != kind || tic.b_type.Value() != kind || tic.a_type.Value() != kind)
        return false;
    switch (tic.format.Value()) {
    case TextureFormat::R16:
        return allow_packed_r16 && kind == ComponentType::FLOAT &&
               tic.Width() != 0 && (tic.Width() % 2) == 0 &&
               tic.BaseLayer() == 0 && tic.max_mip_level == 0 &&
               tic.res_min_mip_level == 0 && tic.res_max_mip_level == 0 &&
               !tic.IsPitchLinear();
    case TextureFormat::R32:
        return kind == ComponentType::UINT || kind == ComponentType::SINT ||
               kind == ComponentType::FLOAT;
    case TextureFormat::R16G16:
        return kind == ComponentType::UINT || kind == ComponentType::SINT ||
               kind == ComponentType::FLOAT || kind == ComponentType::UNORM ||
               kind == ComponentType::SNORM;
    case TextureFormat::A8B8G8R8:
        return kind == ComponentType::UINT || kind == ComponentType::SINT ||
               kind == ComponentType::UNORM || kind == ComponentType::SNORM;
    default:
        return false;
    }
}

// This matches the actual descriptor flattening order, but acts ONLY on
// typed snapshots. It does not acquire cache views, samplers or GPU leases.
[[nodiscard]] inline bool NativeQmdTypedImageLayoutMatches(
    const Shader::Info& info,
    const std::vector<NativeQmdTypedTextureRecord>& typed,
    bool allow_packed_r16 = false) {
    if (typed.size() > kNativeQmdMaxImageHandles) return false;
    std::size_t pos{};
    bool packed_seen = false;
    const auto matches = [&](const auto& descriptions, NativeQmdImageKind kind) {
        for (const auto& desc : descriptions) {
            if (!desc.count || desc.count > typed.size() - pos) return false;
            using Descriptor = std::remove_cvref_t<decltype(desc)>;
            constexpr bool has_type =
                std::is_same_v<Descriptor, Shader::TextureDescriptor> ||
                std::is_same_v<Descriptor, Shader::ImageDescriptor>;
            constexpr bool has_write =
                std::is_same_v<Descriptor, Shader::ImageBufferDescriptor> ||
                std::is_same_v<Descriptor, Shader::ImageDescriptor>;
            for (u32 index = 0; index < desc.count; ++index) {
                const auto& record = typed[pos++];
                const bool writable = [&] {
                    if constexpr (has_write) return desc.is_written;
                    return false;
                }();
                if (record.kind != kind || record.is_written != writable ||
                    record.sampler.has_value() !=
                        (kind == NativeQmdImageKind::SampledTexture))
                    return false;
                const bool null_image =
                    NativeQmdTicIsNull(record.tic) &&
                    (kind == NativeQmdImageKind::SampledTexture ||
                     kind == NativeQmdImageKind::StorageImage);
                if (!null_image && !NativeQmdTicLayoutSupported(record.tic))
                    return false;
                if (null_image) continue;
                bool byte_addressed = false;
                if constexpr (std::is_same_v<Descriptor, Shader::ImageDescriptor>) {
                    byte_addressed = desc.is_byte_addressed;
                    if (byte_addressed) {
                        if (!NativeQmdByteAddressedB32TicMatches(desc, record.tic, allow_packed_r16))
                            return false;
                        if (record.tic.format.Value() == Tegra::Texture::TextureFormat::R16) {
                            if (packed_seen || info.uses_global_memory) return false;
                            packed_seen = true;
                        }
                    }
                }
                // SPIR-V's element type is distinct from its image
                // dimension and explicit format. An integer guest TIC may
                // not be bound to a reflected float sampled/Typeless image
                // (or vice versa). Texture buffers carry no is_integer
                // metadata in this ABI. Explicit typed storage views choose
                // their Vulkan format and are governed by the uniform-width
                // alias check below instead.
                if constexpr (std::is_same_v<Descriptor, Shader::TextureDescriptor> ||
                              std::is_same_v<Descriptor, Shader::ImageDescriptor> ||
                              std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>) {
                    const bool tic_integer =
                        NativeQmdTicPixelFormatIsInteger(record.tic);
                    // The compiler never reflects a depth-compare sampled
                    // texture as an integer image, whatever r_type says.
                    bool desc_integer = desc.is_integer;
                    if constexpr (std::is_same_v<Descriptor, Shader::TextureDescriptor>) {
                        if (desc.is_depth) desc_integer = false;
                    }
                    const bool explicit_storage_format = [&]() {
                        if constexpr (std::is_same_v<Descriptor, Shader::ImageDescriptor> ||
                                      std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>) {
                            return !byte_addressed &&
                                   desc.format != Shader::ImageFormat::Typeless;
                        } else {
                            return false;
                        }
                    }();
                    if (!byte_addressed && !explicit_storage_format &&
                        desc_integer != tic_integer)
                        return false;
                }
                if constexpr (std::is_same_v<Descriptor, Shader::ImageDescriptor> ||
                              std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>) {
                    if (!byte_addressed && !NativeQmdStorageImageFormatMatches(desc.format, record.tic))
                        return false;
                }
                if constexpr (has_type) {
                    // Byte addressing uses integer pixel coordinates regardless of the TIC's
                    // normalized-coordinate bit. The exact 2D type was checked above.
                    if (!byte_addressed && !NativeQmdTicMatchesShaderType(desc.type, record.tic))
                        return false;
                    // SPIR-V texture descriptors carry an explicit MSAA
                    // bit, unlike storage image descriptors. Never infer
                    // multisampled storage from a non-MSAA reflection ABI.
                    const bool tic_msaa =
                        record.tic.msaa_mode.Value() != Tegra::Texture::MsaaMode::Msaa1x1;
                    if constexpr (std::is_same_v<Descriptor, Shader::TextureDescriptor>) {
                        if (desc.is_multisample != tic_msaa) return false;
                    } else if (tic_msaa) {
                        return false;
                    }
                } else if (record.tic.texture_type !=
                               Tegra::Texture::TextureType::Texture1DBuffer ||
                           record.tic.msaa_mode.Value() != Tegra::Texture::MsaaMode::Msaa1x1) {
                    // Buffer images likewise cannot be multisampled.
                    return false;
                }
            }
        }
        return true;
    };
    return matches(info.texture_buffer_descriptors,
                   NativeQmdImageKind::TextureBuffer) &&
           matches(info.image_buffer_descriptors,
                   NativeQmdImageKind::ImageBuffer) &&
           matches(info.texture_descriptors,
                   NativeQmdImageKind::SampledTexture) &&
           matches(info.image_descriptors,
                   NativeQmdImageKind::StorageImage) &&
           pos == typed.size();
}

// Diagnostic-only mirror of NativeQmdTypedImageLayoutMatches: reports the
// first failing predicate and descriptor/TIC fields. Never admits anything.
struct NativeQmdTypedLayoutDiagnostic {
    const char* check{"none"};
    u32 index{0xffffffffU};
    u32 kind{};
    u32 record_kind{};
    u32 desc_type{0xffffffffU};
    u32 desc_format{0xffffffffU};
    u32 desc_integer{};
    u32 desc_written{};
    u32 desc_msaa{};
    u32 desc_byte_addressed{};
    u32 desc_count{};
    u32 tic_format{};
    u32 tic_type{};
    u32 tic_r{};
    u32 tic_g{};
    u32 tic_b{};
    u32 tic_a{};
    u32 tic_msaa{};
    u32 tic_srgb{};
    u32 tic_norm{};
    u32 tic_width{};
    u32 tic_height{};
    u32 tic_depth{};
    u32 typed_size{};
    u32 desc_cbuf_index{~0U};
    u32 desc_cbuf_offset{};
    u32 desc_shift_left{};
    u32 desc_primary_mask{~0U};
    u32 desc_literal_bits{};
    u32 desc_size_shift{};
    u32 desc_handle_program{~0U};
    u32 desc_has_secondary{};
    u32 desc_secondary_cbuf_index{};
    u32 desc_secondary_cbuf_offset{};
    u32 desc_secondary_shift_left{};
    u32 desc_secondary_mask{~0U};
    u32 tic_index{};
    u32 tsc_index{};
    u64 tic_address{};
};

[[nodiscard]] inline bool NativeQmdTypedImageLayoutFirstMismatch(
    const Shader::Info& info,
    const std::vector<NativeQmdTypedTextureRecord>& typed,
    bool allow_packed_r16, NativeQmdTypedLayoutDiagnostic& diagnostic) {
    using namespace Tegra::Texture;
    const auto fail = [&](const char* check) {
        diagnostic.check = check;
        return false;
    };
    diagnostic = {};
    diagnostic.typed_size = static_cast<u32>((std::min)(
        typed.size(), std::size_t{0xffffffffU}));
    if (typed.size() > kNativeQmdMaxImageHandles) return fail("typed_size");
    std::size_t pos{};
    bool packed_seen = false;
    const auto matches = [&](const auto& descriptions,
                             NativeQmdImageKind kind) {
        for (const auto& desc : descriptions) {
            if (!desc.count || desc.count > typed.size() - pos)
                return fail("count");
            using Descriptor = std::remove_cvref_t<decltype(desc)>;
            constexpr bool has_type =
                std::is_same_v<Descriptor, Shader::TextureDescriptor> ||
                std::is_same_v<Descriptor, Shader::ImageDescriptor>;
            constexpr bool has_write =
                std::is_same_v<Descriptor, Shader::ImageBufferDescriptor> ||
                std::is_same_v<Descriptor, Shader::ImageDescriptor>;
            for (u32 index = 0; index < desc.count; ++index) {
                const auto& record = typed[pos];
                diagnostic.index = static_cast<u32>(pos);
                diagnostic.kind = static_cast<u32>(kind);
                diagnostic.record_kind = static_cast<u32>(record.kind);
                diagnostic.desc_count = desc.count;
                diagnostic.desc_cbuf_index = desc.cbuf_index;
                diagnostic.desc_cbuf_offset = desc.cbuf_offset;
                diagnostic.desc_shift_left = desc.shift_left;
                diagnostic.desc_primary_mask = desc.primary_mask;
                diagnostic.desc_literal_bits = desc.literal_bits;
                diagnostic.desc_size_shift = desc.size_shift;
                diagnostic.desc_handle_program = desc.handle_program;
                diagnostic.desc_has_secondary = desc.has_secondary ? 1U : 0U;
                diagnostic.desc_secondary_cbuf_index = desc.secondary_cbuf_index;
                diagnostic.desc_secondary_cbuf_offset = desc.secondary_cbuf_offset;
                diagnostic.desc_secondary_shift_left = desc.secondary_shift_left;
                diagnostic.desc_secondary_mask = desc.secondary_mask;
                diagnostic.tic_index = record.tic_index;
                diagnostic.tsc_index = record.tsc_index;
                diagnostic.tic_address = record.tic.Address();
                diagnostic.tic_format = static_cast<u32>(record.tic.format.Value());
                diagnostic.tic_type =
                    static_cast<u32>(record.tic.texture_type.Value());
                diagnostic.tic_r = static_cast<u32>(record.tic.r_type.Value());
                diagnostic.tic_g = static_cast<u32>(record.tic.g_type.Value());
                diagnostic.tic_b = static_cast<u32>(record.tic.b_type.Value());
                diagnostic.tic_a = static_cast<u32>(record.tic.a_type.Value());
                diagnostic.tic_msaa =
                    static_cast<u32>(record.tic.msaa_mode.Value());
                diagnostic.tic_srgb =
                    static_cast<u32>(record.tic.srgb_conversion.Value());
                diagnostic.tic_norm =
                    static_cast<u32>(record.tic.normalized_coords.Value());
                diagnostic.tic_width = record.tic.Width();
                diagnostic.tic_height = record.tic.Height();
                diagnostic.tic_depth = record.tic.Depth();
                if constexpr (has_type) {
                    diagnostic.desc_type = static_cast<u32>(desc.type);
                }
                if constexpr (has_write)
                    diagnostic.desc_written = desc.is_written ? 1U : 0U;
                if constexpr (std::is_same_v<Descriptor, Shader::ImageDescriptor> ||
                              std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>) {
                    diagnostic.desc_format = static_cast<u32>(desc.format);
                }
                if constexpr (std::is_same_v<Descriptor, Shader::ImageDescriptor>) {
                    diagnostic.desc_byte_addressed =
                        desc.is_byte_addressed ? 1U : 0U;
                }
                if constexpr (std::is_same_v<Descriptor, Shader::TextureDescriptor> ||
                              std::is_same_v<Descriptor, Shader::ImageDescriptor> ||
                              std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>) {
                    diagnostic.desc_integer = desc.is_integer ? 1U : 0U;
                }
                if constexpr (std::is_same_v<Descriptor, Shader::TextureDescriptor>) {
                    diagnostic.desc_msaa = desc.is_multisample ? 1U : 0U;
                }
                ++pos;
                const bool writable = [&] {
                    if constexpr (has_write) return desc.is_written;
                    return false;
                }();
                if (record.kind != kind) return fail("kind");
                if (record.is_written != writable) return fail("write");
                if (record.sampler.has_value() !=
                    (kind == NativeQmdImageKind::SampledTexture))
                    return fail("sampler");
                const bool null_image =
                    NativeQmdTicIsNull(record.tic) &&
                    (kind == NativeQmdImageKind::SampledTexture ||
                     kind == NativeQmdImageKind::StorageImage);
                if (!null_image &&
                    std::strcmp(NativeQmdTicLayoutFailureReason(record.tic), "ok") != 0)
                    return fail("tic_layout");
                if (null_image) continue;
                bool byte_addressed = false;
                if constexpr (std::is_same_v<Descriptor, Shader::ImageDescriptor>) {
                    byte_addressed = desc.is_byte_addressed;
                    if (byte_addressed) {
                        if (!NativeQmdByteAddressedB32TicMatches(
                                desc, record.tic, allow_packed_r16))
                            return fail("byte_b32");
                        if (record.tic.format.Value() == Tegra::Texture::TextureFormat::R16) {
                            if (packed_seen || info.uses_global_memory)
                                return fail("packed_r16");
                            packed_seen = true;
                        }
                    }
                }
                if constexpr (std::is_same_v<Descriptor, Shader::TextureDescriptor> ||
                              std::is_same_v<Descriptor, Shader::ImageDescriptor> ||
                              std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>) {
                    const bool tic_integer =
                        NativeQmdTicPixelFormatIsInteger(record.tic);
                    bool desc_integer = desc.is_integer;
                    if constexpr (std::is_same_v<Descriptor, Shader::TextureDescriptor>) {
                        if (desc.is_depth) desc_integer = false;
                    }
                    const bool explicit_storage_format = [&]() {
                        if constexpr (std::is_same_v<Descriptor, Shader::ImageDescriptor> ||
                                      std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>) {
                            return !byte_addressed &&
                                   desc.format != Shader::ImageFormat::Typeless;
                        } else {
                            return false;
                        }
                    }();
                    if (!byte_addressed && !explicit_storage_format &&
                        desc_integer != tic_integer)
                        return fail("integer");
                }
                if constexpr (std::is_same_v<Descriptor, Shader::ImageDescriptor> ||
                              std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>) {
                    if (!byte_addressed &&
                        !NativeQmdStorageImageFormatMatches(desc.format, record.tic))
                        return fail("storage_format");
                }
                if constexpr (has_type) {
                    if (!byte_addressed &&
                        !NativeQmdTicMatchesShaderType(desc.type, record.tic))
                        return fail("shader_type");
                    const bool tic_msaa = record.tic.msaa_mode.Value() !=
                                          Tegra::Texture::MsaaMode::Msaa1x1;
                    if constexpr (std::is_same_v<Descriptor, Shader::TextureDescriptor>) {
                        if (desc.is_multisample != tic_msaa) return fail("msaa");
                    } else if (tic_msaa) {
                        return fail("msaa");
                    }
                } else if (record.tic.texture_type !=
                               Tegra::Texture::TextureType::Texture1DBuffer ||
                           record.tic.msaa_mode.Value() !=
                               Tegra::Texture::MsaaMode::Msaa1x1) {
                    return fail("buffer_type");
                }
            }
        }
        return true;
    };
    if (!matches(info.texture_buffer_descriptors,
                 NativeQmdImageKind::TextureBuffer))
        return false;
    if (!matches(info.image_buffer_descriptors,
                 NativeQmdImageKind::ImageBuffer))
        return false;
    if (!matches(info.texture_descriptors,
                 NativeQmdImageKind::SampledTexture))
        return false;
    if (!matches(info.image_descriptors,
                 NativeQmdImageKind::StorageImage))
        return false;
    if (pos != typed.size()) return fail("trailing");
    diagnostic.check = "ok";
    return true;
}

// Diagnostic-only detail for DecodeAdmitted failures. Never admits anything;
// values are bounded integers copied from the candidate raw record.
struct NativeQmdDecodeDiagnostic {
    const char* check{"none"};
    u32 index{0xffffffffU};
    u32 records{};
    u32 tic_header{};
    u32 tic_type{};
    u32 tic_format{};
    u32 tic_r{};
    u32 tic_g{};
    u32 tic_b{};
    u32 tic_a{};
    u32 tic_width{};
    u32 tic_height{};
    u32 tic_depth{};
    u32 tic_base{};
    u32 tic_mips{}; // res_min | res_max << 4 | max << 8
    u32 tic_msaa{};
    u32 tic_srgb{};
    u32 tsc_wrap{}; // u | v << 3 | p << 6
    u32 tsc_filter{}; // mag | min << 2 | mip << 4
    u32 tsc_reduction{};
    u32 tsc_min_lod{};
    u32 tsc_max_lod{};
    u32 tsc_srgb{};
};

struct NativeQmdAdmitDiagnostic {
    const char* check{"none"};
    const char* layout{"none"};
    const char* sampler{"none"};
    u32 index{0xffffffffU};
    u32 records{};
    u32 raw_handle{};
    u32 tic_header{};
    u32 tic_type{};
    u32 tic_format{};
    u32 tic_r{};
    u32 tic_g{};
    u32 tic_b{};
    u32 tic_a{};
    u32 tic_width{};
    u32 tic_height{};
    u32 tic_depth{};
    u32 tic_base{};
    u32 tic_mips{}; // res_min | res_max << 4 | max << 8
    u32 tic_msaa{};
    u32 tic_srgb{};
    u32 tsc_wrap{}; // u | v << 3 | p << 6
    u32 tsc_filter{}; // mag | min << 2 | mip << 4
    u32 tsc_reduction{};
    u32 tsc_min_lod{};
    u32 tsc_max_lod{};
    u32 tsc_srgb{};
};

struct NativeQmdTextureTables {
    u64 tic_base{};
    u64 tsc_base{};
    u32 tic_limit{};
    u32 tsc_limit{};
    bool linked_tsc{};

    // A ticket proves the GPU engine epoch, not that TIC/TSC table registers
    // stayed unchanged while shader compilation/guest CBUF reads executed.
    // This check reads only the channel's live registers under the existing
    // TextureCache mutex; all five values belong to one logical table owner.
    [[nodiscard]] bool SameRegisters(u64 live_tic, u32 live_tic_limit,
                                     u64 live_tsc, u32 live_tsc_limit,
                                     bool live_linked_tsc) const noexcept {
        return tic_base == live_tic && tic_limit == live_tic_limit &&
               tsc_base == live_tsc && tsc_limit == live_tsc_limit &&
               linked_tsc == live_linked_tsc;
    }

    // The capture and snapshot check use ONE descriptor-table walker.
    // The first pass owns a vector; the second runs under TextureCache's
    // channel lock without allocating or creating another descriptor array.
    // Refuse a mixed table as soon as any TIC/TSC byte or handle differs.
    template <typename Read, typename Accept>
    [[nodiscard]] bool ForEachCapturedRecord(const NativeQmdResourcePlan& plan,
                                              Read&& read, Accept&& accept) const {
        if (plan.image_handles.empty()) return !plan.requires_tic_tsc;
        if (!plan.requires_tic_tsc ||
            plan.image_handles.size() > kNativeQmdMaxImageHandles)
            return false;
        constexpr u64 gpu_limit = u64{1} << 49;
        constexpr u64 entry_bytes = 32;
        const auto entry_address = [&](u64 base, u32 limit,
                                       u32 index) -> std::optional<u64> {
            if (!base || base >= gpu_limit || (base & (entry_bytes - 1)) ||
                index > limit)
                return std::nullopt;
            const u64 offset = u64{index} * entry_bytes;
            if (offset > gpu_limit - base ||
                entry_bytes > gpu_limit - base - offset)
                return std::nullopt;
            return base + offset;
        };
        for (const auto& handle : plan.image_handles) {
            const auto raw_word = NativeQmdResolvedImageWord(handle);
            if (!raw_word) return false;
            const u32 raw = *raw_word;
            const u32 tic = linked_tsc ? raw : (raw & 0xfffffU);
            const u32 tsc = linked_tsc ? raw : (raw >> 20);
            const auto tic_addr = entry_address(tic_base, tic_limit, tic);
            if (!tic_addr) return false;
            NativeQmdImageTableRecord record{};
            record.kind = handle.kind;
            record.raw_handle = raw;
            record.tic_index = tic;
            record.tsc_index = tsc;
            record.is_written = handle.is_written;
            if (!read(*tic_addr, record.tic_words.data(),
                      sizeof(record.tic_words)))
                return false;
            record.has_sampler = handle.kind == NativeQmdImageKind::SampledTexture;
            if (record.has_sampler) {
                const auto tsc_addr = entry_address(tsc_base, tsc_limit, tsc);
                if (!tsc_addr ||
                    !read(*tsc_addr, record.tsc_words.data(),
                          sizeof(record.tsc_words)))
                    return false;
            }
            if (!accept(record)) return false;
        }
        return true;
    }

    template <typename Read>
    [[nodiscard]] std::optional<std::vector<NativeQmdImageTableRecord>>
    Capture(const NativeQmdResourcePlan& plan, Read&& read) const {
        if (plan.image_handles.size() > kNativeQmdMaxImageHandles)
            return std::nullopt;
        try {
            std::vector<NativeQmdImageTableRecord> captured;
            captured.reserve(plan.image_handles.size());
            if (!ForEachCapturedRecord(
                    plan, std::forward<Read>(read),
                    [&](const NativeQmdImageTableRecord& record) {
                        captured.push_back(record);
                        return true;
                    }))
                return std::nullopt;
            return captured;
        } catch (const std::bad_alloc&) {
            // Untrusted guest descriptors must not unwind GPU compilation
            // on host OOM; no Vulkan image or sampler has been published.
            return std::nullopt;
        }
    }

    // A channel ticket only guards channel ownership. TIC/TSC are guest
    // memory and can change independently while images are being validated.
    // Compare typed fields and complete raw records, never padding bytes.
    // This is a pre-publication check, not a GPU fence or ownership token.
    template <typename Read>
    [[nodiscard]] bool MatchesSnapshot(
        const NativeQmdResourcePlan& plan,
        const std::vector<NativeQmdImageTableRecord>& snapshot,
        Read&& read) const {
        if (plan.image_handles.size() != snapshot.size()) return false;
        std::size_t index{};
        return ForEachCapturedRecord(
            plan, std::forward<Read>(read),
            [&](const NativeQmdImageTableRecord& current) {
                const auto& saved = snapshot[index++];
                return saved.kind == current.kind &&
                       saved.raw_handle == current.raw_handle &&
                       saved.tic_index == current.tic_index &&
                       saved.tsc_index == current.tsc_index &&
                       saved.has_sampler == current.has_sampler &&
                       saved.is_written == current.is_written &&
                       saved.tic_words == current.tic_words &&
                       saved.tsc_words == current.tsc_words;
            });
    }

    // Transcode already admitted snapshot bytes to the EXACT shared cache
    // TICEntry/TSCEntry ABI. Keep every entry on the stack/vector, then
    // check table equality again under the active channel cache lock.
    // No cached image or Vulkan descriptor is created here.
    [[nodiscard]] std::optional<std::vector<NativeQmdTypedTextureRecord>>
    DecodeAdmitted(const NativeQmdResourcePlan& plan,
                   const std::vector<NativeQmdImageTableRecord>& records,
                   NativeQmdDecodeDiagnostic* diagnostic = nullptr) const {
        const auto fail = [&](const char* check)
            -> std::optional<std::vector<NativeQmdTypedTextureRecord>> {
            if (diagnostic) diagnostic->check = check;
            return std::nullopt;
        };
        if (diagnostic) {
            *diagnostic = {};
            diagnostic->records = static_cast<u32>((std::min)(
                records.size(), std::size_t{0xffffffffU}));
        }
        if (plan.image_handles.size() != records.size()) return fail("count");
        if (records.size() > kNativeQmdMaxImageHandles) return fail("too_many");
        if (plan.requires_tic_tsc != !records.empty())
            return fail("requires_tic_tsc");
        try {
        std::vector<NativeQmdTypedTextureRecord> typed;
        typed.reserve(records.size());
        for (std::size_t index = 0; index < records.size(); ++index) {
            const auto& src = records[index];
            const auto& wanted = plan.image_handles[index];
            if (diagnostic) diagnostic->index = static_cast<u32>(index);
            const bool sampled = wanted.kind == NativeQmdImageKind::SampledTexture;
            if (src.kind != wanted.kind || src.is_written != wanted.is_written ||
                src.has_sampler != sampled)
                return fail("record_kind");
            // A captured 32-byte TIC/TSC snapshot belongs to one exact
            // reflected QMD handle, not merely a descriptor of the same
            // texture kind. Refuse a stale/mixed plan before decoding it
            // into the shared TextureCache ABI.
            const auto resolved = NativeQmdResolvedImageWord(wanted);
            if (!resolved) {
                const bool invalid_shift =
                    !wanted.word_resolved &&
                    (!Shader::ValidTextureHandleShift(wanted.primary_shift) ||
                     (wanted.has_secondary &&
                      !Shader::ValidTextureHandleShift(wanted.secondary_shift)));
                return fail(invalid_shift ? "handle_shift" : "handle_width");
            }
            const u32 raw = *resolved;
            if (src.raw_handle != raw) return fail("raw_handle");
            if (src.tic_index != (linked_tsc ? raw : (raw & 0xfffffU)))
                return fail("tic_index");
            if (src.tsc_index != (linked_tsc ? raw : (raw >> 20)))
                return fail("tsc_index");
            NativeQmdTypedTextureRecord entry{};
            entry.kind = src.kind;
            entry.tic_index = src.tic_index;
            entry.tsc_index = src.tsc_index;
            entry.is_written = src.is_written;
            static_assert(sizeof(entry.tic) == sizeof(src.tic_words));
            std::memcpy(&entry.tic, src.tic_words.data(), sizeof(entry.tic));
            if (diagnostic) {
                diagnostic->tic_header =
                    static_cast<u32>(entry.tic.header_version.Value());
                diagnostic->tic_type =
                    static_cast<u32>(entry.tic.texture_type.Value());
                diagnostic->tic_format =
                    static_cast<u32>(entry.tic.format.Value());
                diagnostic->tic_r = static_cast<u32>(entry.tic.r_type.Value());
                diagnostic->tic_g = static_cast<u32>(entry.tic.g_type.Value());
                diagnostic->tic_b = static_cast<u32>(entry.tic.b_type.Value());
                diagnostic->tic_a = static_cast<u32>(entry.tic.a_type.Value());
                diagnostic->tic_width = entry.tic.Width();
                diagnostic->tic_height = entry.tic.Height();
                diagnostic->tic_depth = entry.tic.Depth();
                diagnostic->tic_base = static_cast<u32>(entry.tic.BaseLayer());
                diagnostic->tic_mips =
                    static_cast<u32>(entry.tic.res_min_mip_level.Value()) |
                    (static_cast<u32>(entry.tic.res_max_mip_level.Value()) << 4) |
                    (static_cast<u32>(entry.tic.max_mip_level.Value()) << 8);
                diagnostic->tic_msaa =
                    static_cast<u32>(entry.tic.msaa_mode.Value());
                diagnostic->tic_srgb =
                    static_cast<u32>(entry.tic.srgb_conversion.Value());
            }
            // Native-tiled TICs reuse the legacy base-layer fields for
            // other header data. Clear them before the same policy the
            // shared TextureViewHeader() applies to ImageInfo.
            if (plan.native_tiling) NativeQmdClearTicBaseLayer(entry.tic);
            const bool null_image =
                NativeQmdTicIsNull(entry.tic) &&
                (entry.kind == NativeQmdImageKind::SampledTexture ||
                 entry.kind == NativeQmdImageKind::StorageImage);
            // The same layout, MSAA and texel-budget policy is checked on
            // both captured and replayed typed guest TIC records. A null
            // image descriptor carries no backing layout to validate.
            if (!null_image && !NativeQmdTicLayoutSupported(entry.tic))
                return fail("tic_layout");
            if (sampled) {
                Tegra::Texture::TSCEntry sampler{};
                static_assert(sizeof(sampler) == sizeof(src.tsc_words));
                std::memcpy(&sampler, src.tsc_words.data(), sizeof(sampler));
                if (diagnostic) {
                    diagnostic->tsc_wrap =
                        static_cast<u32>(sampler.wrap_u.Value()) |
                        (static_cast<u32>(sampler.wrap_v.Value()) << 3) |
                        (static_cast<u32>(sampler.wrap_p.Value()) << 6);
                    diagnostic->tsc_filter =
                        static_cast<u32>(sampler.mag_filter.Value()) |
                        (static_cast<u32>(sampler.min_filter.Value()) << 2) |
                        (static_cast<u32>(sampler.mipmap_filter.Value()) << 4);
                    diagnostic->tsc_reduction =
                        static_cast<u32>(sampler.reduction_filter.Value());
                    diagnostic->tsc_min_lod =
                        static_cast<u32>(sampler.min_lod_clamp.Value());
                    diagnostic->tsc_max_lod =
                        static_cast<u32>(sampler.max_lod_clamp.Value());
                    diagnostic->tsc_srgb =
                        static_cast<u32>(sampler.srgb_conversion.Value());
                }
                if (!null_image && !NativeQmdSamplerSupported(sampler))
                    return fail("sampler");
                entry.sampler = sampler;
            }
            typed.emplace_back(std::move(entry));
        }
        return typed;
        } catch (const std::bad_alloc&) {
            // A decoded TIC/TSC record is only a pre-publication snapshot.
            // On OOM, refuse the plan without creating any Vulkan resource.
            return fail("oom");
        }
    }

    // The first native admission boundary: validate actual typed TIC/TSC
    // guest records against the same Maxwell descriptor ABI as TextureCache,
    // but use the authenticated Ampere 49-bit GMMU callback for image spans.
    // No image-view allocation, sampler publication or Vulkan submission.
    template <typename Read, typename Admit>
    [[nodiscard]] std::optional<std::vector<NativeQmdImageTableRecord>>
    CaptureAdmissible(const NativeQmdResourcePlan& plan, Read&& read,
                      Admit&& admit_image,
                      NativeQmdAdmitDiagnostic* diagnostic = nullptr) const {
        const auto fail = [&](const char* check)
            -> std::optional<std::vector<NativeQmdImageTableRecord>> {
            if (diagnostic) diagnostic->check = check;
            return std::nullopt;
        };
        auto records = Capture(plan, std::forward<Read>(read));
        if (!records) return fail("capture");
        if (diagnostic) diagnostic->records = static_cast<u32>(records->size());
        for (std::size_t index = 0; index < records->size(); ++index) {
            const auto& record = (*records)[index];
            Tegra::Texture::TICEntry tic{};
            static_assert(sizeof(tic) == sizeof(record.tic_words));
            std::memcpy(&tic, record.tic_words.data(), sizeof(tic));
            if (diagnostic) {
                diagnostic->index = static_cast<u32>(index);
                diagnostic->raw_handle = record.raw_handle;
                diagnostic->tic_header =
                    static_cast<u32>(tic.header_version.Value());
                diagnostic->tic_type =
                    static_cast<u32>(tic.texture_type.Value());
                diagnostic->tic_format =
                    static_cast<u32>(tic.format.Value());
                diagnostic->tic_r = static_cast<u32>(tic.r_type.Value());
                diagnostic->tic_g = static_cast<u32>(tic.g_type.Value());
                diagnostic->tic_b = static_cast<u32>(tic.b_type.Value());
                diagnostic->tic_a = static_cast<u32>(tic.a_type.Value());
                diagnostic->tic_width = tic.Width();
                diagnostic->tic_height = tic.Height();
                diagnostic->tic_depth = tic.Depth();
                diagnostic->tic_base = static_cast<u32>(tic.BaseLayer());
                diagnostic->tic_mips =
                    static_cast<u32>(tic.res_min_mip_level.Value()) |
                    (static_cast<u32>(tic.res_max_mip_level.Value()) << 4) |
                    (static_cast<u32>(tic.max_mip_level.Value()) << 8);
                diagnostic->tic_msaa =
                    static_cast<u32>(tic.msaa_mode.Value());
                diagnostic->tic_srgb =
                    static_cast<u32>(tic.srgb_conversion.Value());
            }
            if (plan.native_tiling) NativeQmdClearTicBaseLayer(tic);
            const bool null_image =
                NativeQmdTicIsNull(tic) &&
                (record.kind == NativeQmdImageKind::SampledTexture ||
                 record.kind == NativeQmdImageKind::StorageImage);
            if (!null_image && !NativeQmdTicLayoutSupported(tic)) {
                if (diagnostic)
                    diagnostic->layout = NativeQmdTicLayoutFailureReason(tic);
                return fail("tic_layout");
            }
            if (record.has_sampler) {
                // A nonzero TSC is not necessarily a supported Vulkan
                // sampler. Decode the same TSCEntry ABI as TextureCache
                // and verify the filter/reduction enums before allocation.
                Tegra::Texture::TSCEntry sampler{};
                static_assert(sizeof(sampler) == sizeof(record.tsc_words));
                std::memcpy(&sampler, record.tsc_words.data(), sizeof(sampler));
                if (diagnostic) {
                    diagnostic->tsc_wrap =
                        static_cast<u32>(sampler.wrap_u.Value()) |
                        (static_cast<u32>(sampler.wrap_v.Value()) << 3) |
                        (static_cast<u32>(sampler.wrap_p.Value()) << 6);
                    diagnostic->tsc_filter =
                        static_cast<u32>(sampler.mag_filter.Value()) |
                        (static_cast<u32>(sampler.min_filter.Value()) << 2) |
                        (static_cast<u32>(sampler.mipmap_filter.Value()) << 4);
                    diagnostic->tsc_reduction =
                        static_cast<u32>(sampler.reduction_filter.Value());
                    diagnostic->tsc_min_lod =
                        static_cast<u32>(sampler.min_lod_clamp.Value());
                    diagnostic->tsc_max_lod =
                        static_cast<u32>(sampler.max_lod_clamp.Value());
                    diagnostic->tsc_srgb =
                        static_cast<u32>(sampler.srgb_conversion.Value());
                }
                if (!null_image && !NativeQmdSamplerSupported(sampler)) {
                    if (diagnostic)
                        diagnostic->sampler = NativeQmdSamplerFailureReason(sampler);
                    return fail("sampler");
                }
            }
            if (!null_image && !admit_image(tic))
                return fail("admit_image");
        }
        // Texture layout probing can take time. Detect guest table writes
        // during that interval before the renderer accepts the plan.
        if (!MatchesSnapshot(plan, *records, read)) return fail("snapshot");
        return records;
    }
};

// Authenticated QMD CBUF word reader for BRX jump tables. It applies the
// same bounded 49-bit GMMU and 64-KiB window rules as ReadCbufValue, and
// returns nullopt instead of throwing across the capture callback. Only the
// eight real QMD3 banks exist; root tables 24..31 are not compute CBUFs.
[[nodiscard]] inline std::optional<u32> ReadNativeQmdComputeCbuf(
    const Tegra::NativeComputeLaunch& launch, NativeQmdRead read,
    void* context, u32 index, u32 offset) noexcept {
    if (!read || index >= launch.constant_buffers.size() || (offset & 3U) ||
        offset > 0x10000U - sizeof(u32))
        return std::nullopt;
    const auto& cbuf = launch.constant_buffers[index];
    if (!cbuf.enabled || !cbuf.size || offset > cbuf.size ||
        sizeof(u32) > cbuf.size - offset)
        return std::nullopt;
    constexpr u64 limit = u64{1} << 49;
    if (cbuf.gpu_address >= limit ||
        offset > limit - cbuf.gpu_address ||
        sizeof(u32) > limit - cbuf.gpu_address - offset)
        return std::nullopt;
    try {
        u32 value{};
        if (!read(context, cbuf.gpu_address + offset, &value, sizeof(value)))
            return std::nullopt;
        return value;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

// Callback context for CaptureNativeComputeShaderChecked in the renderers
// and the captured-QMD compiler.
struct NativeQmdComputeCbufCapture {
    const Tegra::NativeComputeLaunch* launch{};
    NativeQmdRead read{};
    void* context{};
};

// Exact compiler-visible guest observations. A successful native compute
// compilation records these reads so an unchanged environment can reuse
// its SPIR-V without retranslation; any changed value or failed replay
// falls back to the normal compiler path.
struct NativeQmdCompileInputEvent {
    enum class Kind : std::uint8_t {
        CbufValue,
        TextureType,
        TexturePixelFormat,
        TextureFormatInteger,
        ReplaceConstBuffer,
    };
    Kind kind{};
    u32 a{};
    u32 b{};
    u64 value{};
};

struct NativeQmdCompileInputTrace {
    std::vector<NativeQmdCompileInputEvent> events;
    bool valid{true};
};

[[nodiscard]] inline std::optional<u32> ReadNativeQmdComputeCaptureCbuf(
    void* context, u32 bank, u32 offset) {
    const auto* const owner =
        static_cast<const NativeQmdComputeCbufCapture*>(context);
    if (!owner || !owner->launch) return std::nullopt;
    return ReadNativeQmdComputeCbuf(*owner->launch, owner->read,
                                    owner->context, bank, offset);
}

class NativeQmdComputeEnvironment final : public Shader::Environment {
public:
    NativeQmdComputeEnvironment(
        Tegra::NativeComputeLaunch launch_,
        NativeQmdRead read_, void* context_,
        std::unique_ptr<Shader::Environment> texture_source_)
        : launch{std::move(launch_)}, read{read_}, context{context_},
          texture_source{std::move(texture_source_)} {
        stage = Shader::Stage::Compute;
        // Native code has no guest graphics SPH; NativeMaxwellEnvironment
        // supplies its own reviewed synthetic prefix after shader capture.
        start_address = 0;
        is_proprietary_driver = true;
        if (!read || !texture_source ||
            texture_source->ShaderStage() != Shader::Stage::Compute ||
            !launch.program_address ||
            launch.program_address >= (u64{1} << 49))
            throw std::invalid_argument{"invalid native QMD Compute environment"};
        if (u64{launch.local_pos_bytes} + launch.local_crs_bytes > (1ULL << 24))
            throw std::invalid_argument{"overlapping native local memory allocations"};
        for (const auto dim : launch.block)
            if (!dim) throw std::invalid_argument{"zero native Compute block dimension"};
        for (const auto dim : launch.grid)
            if (!dim) throw std::invalid_argument{"zero native Compute grid dimension"};
    }

    [[nodiscard]] u64 ReadInstruction(u32) override {
        // Native 128-bit Ampere instructions are never Maxwell words.
        // Only NativeMaxwellEnvironment may supply the translated image.
        throw std::logic_error{"raw QMD3 instruction cannot enter Maxwell decoder"};
    }

    [[nodiscard]] u32 ReadCbufValue(u32 index, u32 offset) override {
        // Native shader constant banks expose exactly 64 KiB even when
        // the underlying GMMU allocation or QMD size is larger. Never read
        // adjacent guest memory through an oversized descriptor.
        if (index >= launch.constant_buffers.size() || (offset & 3U) ||
            offset > 0x10000U - sizeof(u32))
            throw std::out_of_range{"invalid native Compute CBUF word"};
        const auto& cbuf = launch.constant_buffers[index];
        if (!cbuf.enabled || !cbuf.size || offset > cbuf.size ||
            sizeof(u32) > cbuf.size - offset)
            throw std::out_of_range{"native Compute CBUF is disabled or too short"};
        constexpr u64 limit = u64{1} << 49;
        if (cbuf.gpu_address >= limit ||
            offset > limit - cbuf.gpu_address ||
            sizeof(u32) > limit - cbuf.gpu_address - offset)
            throw std::out_of_range{"native Compute CBUF crosses GPU VA limit"};
        u32 value{};
        if (!read(context, cbuf.gpu_address + offset, &value, sizeof(value)))
            throw std::out_of_range{"native Compute CBUF GMMU is unmapped"};
        RecordCompileInput(NativeQmdCompileInputEvent::Kind::CbufValue, index,
                           offset, value);
        return value;
    }

    [[nodiscard]] Shader::TextureType ReadTextureType(u32 handle) override {
        const auto result = texture_source->ReadTextureType(handle);
        RecordCompileInput(NativeQmdCompileInputEvent::Kind::TextureType, handle,
                           0, static_cast<u32>(result));
        return result;
    }
    [[nodiscard]] Shader::TexturePixelFormat ReadTexturePixelFormat(u32 handle) override {
        const auto result = texture_source->ReadTexturePixelFormat(handle);
        RecordCompileInput(NativeQmdCompileInputEvent::Kind::TexturePixelFormat,
                           handle, 0, static_cast<u32>(result));
        return result;
    }
    [[nodiscard]] bool IsTexturePixelFormatInteger(u32 handle) override {
        const bool result = texture_source->IsTexturePixelFormatInteger(handle);
        RecordCompileInput(NativeQmdCompileInputEvent::Kind::TextureFormatInteger,
                           handle, 0, result ? 1U : 0U);
        return result;
    }
    [[nodiscard]] u32 ReadViewportTransformState() override {
        return texture_source->ReadViewportTransformState();
    }
    [[nodiscard]] u32 TextureBoundBuffer() const override {
        return texture_source->TextureBoundBuffer();
    }
    [[nodiscard]] u32 LocalMemorySize() const override {
        return launch.local_pos_bytes + launch.local_crs_bytes;
    }
    [[nodiscard]] u32 LocalMemoryHighSize() const override {
        return launch.local_crs_bytes;
    }
    [[nodiscard]] u32 SharedMemorySize() const override {
        return launch.shared_bytes;
    }
    [[nodiscard]] std::array<u32, 3> WorkgroupSize() const override {
        return launch.block;
    }
    [[nodiscard]] bool HasHLEMacroState() const override {
        return texture_source->HasHLEMacroState();
    }
    [[nodiscard]] std::optional<Shader::ReplaceConstant> GetReplaceConstBuffer(
        u32 bank, u32 offset) override {
        auto replacement = texture_source->GetReplaceConstBuffer(bank, offset);
        const u64 encoded = replacement
            ? (u64{1} << 32) | static_cast<u32>(*replacement) : 0;
        RecordCompileInput(NativeQmdCompileInputEvent::Kind::ReplaceConstBuffer,
                           bank, offset, encoded);
        return replacement;
    }
    void Dump(u64, u64) override {
        // Never use the Switch 1 shader dumper on NS2 Ampere code.
    }

    // Capture the complete 16-byte SSBO descriptor with one coherent GMMU
    // read. Four independent word reads could splice an old GPU-written
    // address together with a newer length/tag while a producer updates
    // the descriptor. Re-read entire records at the pre/post-bind epoch
    // checks already performed by the native Vulkan owner.
    [[nodiscard]] std::array<u32, 4> ReadStorageDescriptor(
        u32 bank, u32 offset) {
        if (bank >= launch.constant_buffers.size() || (offset & 3U) ||
            offset > 0x10000U - 4U * sizeof(u32))
            throw std::out_of_range{"invalid native SSBO descriptor alignment/bank"};
        const auto& cbuf = launch.constant_buffers[bank];
        constexpr u64 limit = u64{1} << 49;
        constexpr u32 bytes = 4U * sizeof(u32);
        if (!cbuf.enabled || !cbuf.size || offset > cbuf.size ||
            bytes > cbuf.size - offset ||
            cbuf.gpu_address >= limit ||
            offset > limit - cbuf.gpu_address ||
            bytes > limit - cbuf.gpu_address - offset)
            throw std::out_of_range{"native SSBO descriptor outside mapped CBUF"};
        std::array<u32, 4> descriptor{};
        if (!read(context, cbuf.gpu_address + offset,
                  descriptor.data(), sizeof(descriptor)))
            throw std::out_of_range{"native SSBO descriptor GMMU read failed"};
        return descriptor;
    }

    [[nodiscard]] std::optional<NativeQmdResourcePlan> BuildResourcePlan(
        const Shader::Info& shader_info,
        NativeQmdPlanDiagnostic* diagnostic = nullptr) {
        constexpr u64 gpu_limit = u64{1} << 49;
        NativeQmdResourcePlan result{};
        if (diagnostic) {
            *diagnostic = {};
            diagnostic->shader_mask = shader_info.constant_buffer_mask;
            diagnostic->cbuf_indirect = shader_info.uses_cbuf_indirect;
            diagnostic->uses_global = shader_info.uses_global_memory;
            diagnostic->stores_global = shader_info.stores_global_memory;
            diagnostic->storage_slots =
                static_cast<u32>(shader_info.storage_buffers_descriptors.size());
            diagnostic->image_slots = static_cast<u32>(
                shader_info.texture_buffer_descriptors.size() +
                shader_info.image_buffer_descriptors.size() +
                shader_info.texture_descriptors.size() +
                shader_info.image_descriptors.size());
            diagnostic->nvn_used =
                static_cast<u32>(shader_info.nvn_buffer_used.to_ulong());
            diagnostic->nvn_base = shader_info.nvn_buffer_base;
            for (std::size_t i = 0; i < launch.constant_buffers.size(); ++i) {
                if (launch.constant_buffers[i].enabled)
                    diagnostic->enabled_mask |= u32{1} << i;
            }
        }
        u32 declared_banks{};
        const auto fail = [&](const char* reason) {
            if (diagnostic) {
                diagnostic->reason = reason;
                diagnostic->declared_mask = declared_banks;
            }
            return std::optional<NativeQmdResourcePlan>{};
        };
        // The native QMD carries exactly 8 CBUFs; Maxwell's synthetic
        // SPIR-V metadata can address up to 18, but those extra bindings
        // cannot be silently redirected to a Switch 1 constant buffer.
        if ((shader_info.constant_buffer_mask & ~u32{0xff}) != 0)
            return fail("cbuf_mask_above_8");
        if (shader_info.uses_cbuf_indirect &&
            !shader_info.constant_buffer_mask)
            return fail("indirect_without_mask");
        for (const auto& desc : shader_info.constant_buffer_descriptors) {
            if (diagnostic) {
                diagnostic->desc_index = desc.index;
                diagnostic->desc_count = desc.count;
                diagnostic->descriptor_count = 1;
            }
            if (!desc.count || desc.index >= launch.constant_buffers.size() ||
                desc.count > launch.constant_buffers.size() - desc.index)
                return fail("cbuf_descriptor_range");
            for (u32 i = 0; i < desc.count; ++i) {
                const auto index = desc.index + i;
                const u32 bit = u32{1} << index;
                const auto& cbuf = launch.constant_buffers[index];
                if (diagnostic) {
                    diagnostic->bank = index;
                    diagnostic->offset = 0;
                    diagnostic->cbuf_size = cbuf.size;
                    diagnostic->cbuf_used =
                        shader_info.constant_buffer_used_sizes[index];
                    diagnostic->cbuf_enabled = cbuf.enabled ? 1U : 0U;
                }
                if (declared_banks & bit)
                    return fail("cbuf_duplicate_bank");
                if (!cbuf.enabled)
                    return fail("cbuf_bank_disabled");
                if (!cbuf.size)
                    return fail("cbuf_bank_empty");
                const u32 used = shader_info.constant_buffer_used_sizes[index];
                const u32 static_used =
                    shader_info.constant_buffer_static_used_sizes[index];
                // A direct static-offset shader with one dynamic CBUF load
                // carries the conservative 64 KiB marker. Only its proven
                // static footprint must fit a smaller QMD CBUF; indirect
                // register-selected banks stay strict. Offsets above 64 KiB
                // are rejected on every path.
                if (used > 0x10000U || static_used > 0x10000U)
                    return fail("cbuf_used_above_64k");
                if (shader_info.uses_cbuf_indirect) {
                    if (used > cbuf.size)
                        return fail("cbuf_used_exceeds_size");
                } else if (used == 0x10000U) {
                    if (static_used > cbuf.size)
                        return fail("cbuf_used_exceeds_size");
                } else if (used > cbuf.size) {
                    return fail("cbuf_used_exceeds_size");
                }
                declared_banks |= bit;
                // Vulkan UBO range must not expose more than the hardware
                // 64-KiB shader CBUF window, even if QMD reserves more VA.
                result.uniform_buffers.push_back(
                    {index, cbuf.gpu_address, (std::min)(cbuf.size, 0x10000U)});
            }
        }
        // A required shader bank without a matching CBUF descriptor cannot
        // be bound. Reject instead of accepting a partial layout.
        if (shader_info.constant_buffer_mask != declared_banks)
            return fail("cbuf_mask_mismatch");
        // Shader SSBO descriptors are 16-byte records inside the QMD CBUF
        // (target VA low, target VA high, length, tag). The maintained
        // BufferCache uses that exact guest descriptor layout. Read the same
        // words through our 49-bit, mapping-checked QMD Compute Environment.
        try {
            u32 storage_desc_index{};
            for (const auto& desc : shader_info.storage_buffers_descriptors) {
                if (diagnostic) {
                    diagnostic->desc_index = storage_desc_index++;
                    diagnostic->desc_count = desc.count;
                    diagnostic->descriptor_count = 2;
                    diagnostic->bank = desc.cbuf_index;
                    diagnostic->offset = desc.cbuf_offset;
                    diagnostic->cbuf_size =
                        desc.cbuf_index < launch.constant_buffers.size()
                            ? launch.constant_buffers[desc.cbuf_index].size
                            : 0U;
                }
                // Flatten 16-byte native QMD3 SSBO arrays in reflection order.
                // Reject truncated CBUFs and flattened layouts beyond reflection capacity.
                if (!desc.count || result.storage_buffers.size() > kNativeQmdStorageSlots ||
                    desc.count > kNativeQmdStorageSlots - result.storage_buffers.size() ||
                    desc.cbuf_index >= launch.constant_buffers.size() ||
                    (desc.cbuf_offset & 3U) ||
                    desc.cbuf_offset > 0x10000U - 16U * desc.count)
                    return fail("storage_descriptor_invalid");
                for (u32 index = 0; index < desc.count; ++index) {
                    const u32 offset = desc.cbuf_offset + index * 16U;
                    const auto record = ReadStorageDescriptor(desc.cbuf_index, offset);
                    const u32 lo = record[0], hi = record[1];
                    const u32 bytes = record[2], tag = record[3];
                    if (diagnostic) {
                        diagnostic->offset = offset;
                        diagnostic->record_lo = lo;
                        diagnostic->record_hi = hi;
                        diagnostic->record_bytes = bytes;
                        diagnostic->record_tag = tag;
                    }
                    if ((hi & ~u32{0x1ffff}) != 0)
                        return fail("storage_hi_invalid");
                    const u64 target = (u64{hi} << 32) | lo;
                    if (target >= gpu_limit)
                        return fail("storage_target_invalid");
                    if (bytes && bytes > gpu_limit - target)
                        return fail("storage_bytes_invalid");
                    const bool known_size = tag == 0 && bytes != 0;
                    const bool null_record = target == 0 && bytes == 0;
                    if (!known_size) {
                        if (diagnostic && diagnostic->unknown_index == 0xffffffffU) {
                            diagnostic->unknown_index =
                                static_cast<u32>(result.storage_buffers.size());
                            diagnostic->unknown_lo = lo;
                            diagnostic->unknown_hi = hi;
                            diagnostic->unknown_bytes = bytes;
                            diagnostic->unknown_tag = tag;
                        }
                        result.requires_memory_layout = true;
                    }
                    result.storage_buffers.push_back(
                        {target, known_size ? bytes : 0U, desc.is_written, known_size,
                         null_record, bytes, tag});
                }
            }
        } catch (const std::exception&) {
            return fail("storage_descriptor_read_exception");
        }
        // P2.2: read reflected texture handle WORDS through this generation's
        // authenticated, 49-bit QMD CBUF, in the SAME descriptor order as
        // the shared Vulkan ComputePipeline. Do not guess Ampere TIC/TSC
        // table layouts, reinterpret them as Kepler, or invent image views.
        // Every image still fails closed until the cache owns the table and
        // validates formats, mappings, sampler state and GPU lifetime.
        const auto capture_images = [&](const auto& descriptors,
                                        NativeQmdImageKind kind) -> bool {
            const auto image_fail = [&](const char* why) {
                if (diagnostic) diagnostic->reason = why;
                return false;
            };
            for (const auto& desc : descriptors) {
                const bool immediate = desc.cbuf_index == Shader::IMMEDIATE_HANDLE_CBUF_INDEX;
                if (diagnostic) {
                    diagnostic->descriptor_count = 3;
                    diagnostic->bank = desc.cbuf_index;
                    diagnostic->desc_count = desc.count;
                    diagnostic->offset = desc.cbuf_offset;
                }
                if (!desc.count ||
                    result.image_handles.size() > kNativeQmdMaxImageHandles ||
                    desc.count > kNativeQmdMaxImageHandles - result.image_handles.size() ||
                    desc.size_shift >= 32 || !Shader::ValidTextureHandleShift(desc.shift_left) ||
                    (immediate ? (desc.count != 1 || desc.shift_left != 0 || desc.primary_mask != ~0U || desc.literal_bits != 0)
                               : (desc.cbuf_offset & 3U) != 0))
                    return image_fail("image_descriptor_invalid");
                using Descriptor = std::decay_t<decltype(desc)>;
                constexpr bool has_pair =
                    std::is_same_v<Descriptor, Shader::TextureDescriptor> ||
                    std::is_same_v<Descriptor, Shader::TextureBufferDescriptor> ||
                    std::is_same_v<Descriptor, Shader::ImageDescriptor> ||
                    std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>;
                bool separate = false;
                if constexpr (has_pair) {
                    separate = desc.has_secondary;
                    if ((immediate && (separate || desc.secondary_is_dynamic)) ||
                        (desc.secondary_is_dynamic && !separate) ||
                        (separate && (!Shader::ValidTextureHandleShift(desc.secondary_shift_left) ||
                                      (desc.secondary_cbuf_offset & 3U))))
                        return image_fail("image_secondary_invalid");
                }
                // Bindless handles computed at compile time are symbolic
                // handle programs. Evaluate them against the same live QMD
                // CBUF before resolving TIC/TSC, instead of reading the
                // placeholder CBUF[0][0] word.
                if (desc.handle_program != ~0U) {
                    bool has_secondary_fields = false;
                    if constexpr (has_pair)
                        has_secondary_fields =
                            desc.has_secondary || desc.secondary_is_dynamic;
                    if (desc.handle_program >= shader_info.handle_programs.size())
                        return image_fail("handle_program_index");
                    if (desc.count != 1 || immediate || desc.cbuf_index != 0 ||
                        desc.cbuf_offset != 0 || desc.shift_left != 0 ||
                        desc.primary_mask != ~0U || desc.literal_bits != 0 ||
                        has_secondary_fields)
                        return image_fail("handle_program_shape");
                    const auto& program =
                        shader_info.handle_programs[desc.handle_program];
                    bool read_failed = false;
                    bool storage_rejected = false;
                    const auto evaluated = Shader::EvaluateHandleProgram(
                        program,
                        [&](u32 bank, u32 offset) -> u32 {
                            try {
                                return ReadCbufValue(bank, offset);
                            } catch (const std::exception&) {
                                read_failed = true;
                                return 0U;
                            }
                        },
                        [&](u32 binding, u32 offset) -> u32 {
                            if (binding >= result.storage_buffers.size()) {
                                storage_rejected = true;
                                return 0U;
                            }
                            const auto& storage = result.storage_buffers[binding];
                            constexpr u64 limit = u64{1} << 49;
                            constexpr u32 bytes = sizeof(u32);
                            if (!storage.known_size || storage.bytes == 0 ||
                                storage.null_record || storage.gpu_address == 0 ||
                                storage.gpu_address >= limit || (offset & 3U) != 0 ||
                                offset > storage.bytes ||
                                storage.bytes - offset < bytes ||
                                offset > limit - storage.gpu_address ||
                                bytes > limit - storage.gpu_address - offset) {
                                storage_rejected = true;
                                return 0U;
                            }
                            u32 word{};
                            try {
                                if (!read(context, storage.gpu_address + offset, &word,
                                          sizeof(word))) {
                                    read_failed = true;
                                    return 0U;
                                }
                            } catch (const std::exception&) {
                                read_failed = true;
                                return 0U;
                            }
                            return word;
                        },
                        0U);
                    if (storage_rejected)
                        return image_fail("handle_program_storage");
                    if (read_failed) return image_fail("handle_program_read");
                    if (!evaluated) return image_fail("handle_program_invalid");
                    NativeQmdImageHandle record{};
                    record.kind = kind;
                    record.primary_word = *evaluated;
                    record.word_resolved = true;
                    if constexpr (std::is_same_v<Descriptor, Shader::ImageDescriptor> ||
                                  std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>)
                        record.is_written = desc.is_written;
                    result.image_handles.push_back(record);
                    continue;
                }
                for (u32 index = 0; index < desc.count; ++index) {
                    const u64 stride = u64{index} << desc.size_shift;
                    const u64 first = u64{desc.cbuf_offset} + stride;
                    if (!immediate && first > 0x10000U - sizeof(u32))
                        return image_fail("image_offset_invalid");
                    NativeQmdImageHandle record{};
                    record.kind = kind;
                    // The raw literal is not a GPU address. It still enters
                    // the exact same TIC/TSC table and lifetime validation.
                    record.primary_word = immediate ? desc.cbuf_offset
                        : ReadCbufValue(desc.cbuf_index, static_cast<u32>(first)) & desc.primary_mask;
                    record.primary_shift = desc.shift_left;
                    record.literal_bits = desc.literal_bits;
                    if constexpr (has_pair) {
                        record.has_secondary = separate;
                        if (separate) {
                            // Keep the FC27 fixed sampler fixed. Only an
                            // authenticated shared-index pair advances both.
                            // Use the full 64-bit stride before CBUF bounds.
                            const u64 second = Shader::SecondaryTextureHandleOffset(desc, stride);
                            if (second > 0x10000U - sizeof(u32))
                                return image_fail("image_secondary_offset_invalid");
                            record.secondary_word = ReadCbufValue(
                                desc.secondary_cbuf_index, static_cast<u32>(second)) & desc.secondary_mask;
                            record.secondary_shift = desc.secondary_shift_left;
                        }
                    }
                    if constexpr (std::is_same_v<Descriptor, Shader::ImageDescriptor> ||
                                  std::is_same_v<Descriptor, Shader::ImageBufferDescriptor>)
                        record.is_written = desc.is_written;
                    result.image_handles.push_back(record);
                }
            }
            return true;
        };
        try {
            const auto capture_all = [&] {
                return capture_images(shader_info.texture_buffer_descriptors,
                                      NativeQmdImageKind::TextureBuffer) &&
                       capture_images(shader_info.image_buffer_descriptors,
                                      NativeQmdImageKind::ImageBuffer) &&
                       capture_images(shader_info.texture_descriptors,
                                      NativeQmdImageKind::SampledTexture) &&
                       capture_images(shader_info.image_descriptors,
                                      NativeQmdImageKind::StorageImage);
            };
            if (!capture_all()) {
                const char* why =
                    (diagnostic && std::strcmp(diagnostic->reason, "none") != 0)
                        ? diagnostic->reason : "image_capture_failed";
                return fail(why);
            }
        } catch (const std::exception&) {
            return fail("image_handle_exception"); // unmapped/truncated CBUF must not dispatch
        }
        result.requires_tic_tsc = !result.image_handles.empty();
        result.uses_global_memory = shader_info.uses_global_memory ||
            shader_info.stores_global_memory;
        // Plan construction cannot know the host device alignment. One-byte
        // alignment here proves reflected descriptor order and actual sizes;
        // ConfigureNative checks the real Vulkan alignment before binding.
        if (!NativeQmdGlobalMemoryLayoutMatches(shader_info, result, 1)) {
            const char* why = "global_layout_mismatch";
            bool has_uniform_bank = false;
            bool has_used_slot = false;
            if (!result.uses_global_memory) {
                why = "global_flag_mismatch";
            } else if (shader_info.storage_buffers_descriptors.empty()) {
                why = "global_no_descriptors";
            } else if (shader_info.storage_buffers_descriptors.size() !=
                       result.storage_buffers.size()) {
                why = "global_plan_count";
            } else if (result.requires_memory_layout) {
                why = "global_unknown_size";
            } else if (!Shader::HasCompleteNativeQmdStorageRoutes(shader_info)) {
                why = "global_routes";
            } else {
                for (std::size_t i = 0;
                     i < shader_info.storage_buffers_descriptors.size(); ++i) {
                    const auto& desc = shader_info.storage_buffers_descriptors[i];
                    const auto& storage = result.storage_buffers[i];
                    if (diagnostic) {
                        diagnostic->desc_index = static_cast<u32>(i);
                        diagnostic->bank = desc.cbuf_index;
                        diagnostic->offset = desc.cbuf_offset;
                        diagnostic->known_size = storage.known_size ? 1U : 0U;
                        diagnostic->is_written = storage.is_written ? 1U : 0U;
                    }
                    if (!storage.known_size || !storage.bytes ||
                        !storage.gpu_address) {
                        why = "global_storage_empty";
                        break;
                    }
                    if (shader_info.stores_global_memory && !storage.is_written) {
                        why = "global_storage_not_written";
                        break;
                    }
                    if (desc.count != 1) {
                        why = "global_descriptor_singleton";
                        break;
                    }
                    if (!Shader::IsNvnStorageBufferUsed(shader_info, desc) &&
                        !Shader::IsDirectNativeQmdStorageBinding(
                            shader_info, static_cast<u32>(i))) {
                        why = "global_storage_route";
                        break;
                    }
                    if ((desc.cbuf_offset & 7U) ||
                        desc.cbuf_offset > 0x10000U - 16U) {
                        why = "global_storage_offset";
                        break;
                    }
                    has_uniform_bank = false;
                    for (const auto& cbuf : result.uniform_buffers) {
                        if (cbuf.qmd_index == desc.cbuf_index &&
                            desc.cbuf_offset + 16U <= cbuf.bytes)
                            has_uniform_bank = true;
                    }
                    if (!has_uniform_bank) {
                        why = "global_no_uniform_bank";
                        break;
                    }
                    has_used_slot = true;
                }
                if (std::strcmp(why, "global_layout_mismatch") == 0 &&
                    !has_used_slot)
                    why = "global_no_used_slot";
            }
            if (diagnostic) {
                diagnostic->routes_ok =
                    Shader::HasCompleteNativeQmdStorageRoutes(shader_info) ? 1U : 0U;
                diagnostic->has_uniform_bank = has_uniform_bank ? 1U : 0U;
                diagnostic->has_used_slot = has_used_slot ? 1U : 0U;
            }
            return fail(why);
        }
        result.global_layout_resolved = result.uses_global_memory;
        return result;
    }

    // Record the exact compiler-visible environment observations. A cache
    // hit replays them against this live environment; every mismatch or
    // exception is a miss, never a partial match. Inactive by default.
    void BeginCompileInputTrace() noexcept {
        compile_input_trace = {};
        trace_active = true;
    }
    [[nodiscard]] NativeQmdCompileInputTrace EndCompileInputTrace() noexcept {
        trace_active = false;
        return std::move(compile_input_trace);
    }
    [[nodiscard]] bool MatchesCompileInputTrace(
        const NativeQmdCompileInputTrace& expected) {
        if (!expected.valid) return false;
        const bool was_active = trace_active;
        trace_active = false;
        bool matches = true;
        try {
            for (const auto& event : expected.events) {
                u64 value{};
                switch (event.kind) {
                case NativeQmdCompileInputEvent::Kind::CbufValue:
                    value = ReadCbufValue(event.a, event.b);
                    break;
                case NativeQmdCompileInputEvent::Kind::TextureType:
                    value = static_cast<u32>(ReadTextureType(event.a));
                    break;
                case NativeQmdCompileInputEvent::Kind::TexturePixelFormat:
                    value = static_cast<u32>(ReadTexturePixelFormat(event.a));
                    break;
                case NativeQmdCompileInputEvent::Kind::TextureFormatInteger:
                    value = IsTexturePixelFormatInteger(event.a) ? 1U : 0U;
                    break;
                case NativeQmdCompileInputEvent::Kind::ReplaceConstBuffer: {
                    const auto replacement =
                        GetReplaceConstBuffer(event.a, event.b);
                    value = replacement
                        ? (u64{1} << 32) | static_cast<u32>(*replacement) : 0;
                    break;
                }
                default:
                    matches = false;
                    break;
                }
                if (!matches || value != event.value) {
                    matches = false;
                    break;
                }
            }
        } catch (...) {
            matches = false;
        }
        trace_active = was_active;
        return matches;
    }

    [[nodiscard]] const Tegra::NativeComputeLaunch& Launch() const noexcept {
        return launch;
    }

private:
    void FailCompileInputTrace() noexcept {
        // Never cache a truncated or failed trace as an empty match.
        compile_input_trace.valid = false;
        compile_input_trace.events.clear();
        trace_active = false;
    }
    void RecordCompileInput(NativeQmdCompileInputEvent::Kind kind, u32 a,
                            u32 b, u64 value) noexcept {
        if (!trace_active) return;
        if (compile_input_trace.events.size() >= kMaxCompileInputEvents) {
            FailCompileInputTrace();
            return;
        }
        try {
            compile_input_trace.events.push_back({kind, a, b, value});
        } catch (...) {
            // Recording failure must not reject an otherwise valid compile.
            FailCompileInputTrace();
        }
    }

    static constexpr std::size_t kMaxCompileInputEvents = 16 * 1024;
    Tegra::NativeComputeLaunch launch;
    NativeQmdRead read{};
    void* context{};
    std::unique_ptr<Shader::Environment> texture_source;
    NativeQmdCompileInputTrace compile_input_trace;
    bool trace_active{};
};
} // namespace Shader::Ampere
