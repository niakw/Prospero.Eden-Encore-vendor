// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstddef>
#include <optional>
#include <utility>

#include "shader_recompiler/frontend/ampere/maxwell_environment.h"
#include "shader_recompiler/frontend/ampere/maxwell_image.h"
#include "shader_recompiler/frontend/ampere/native_qmd_compute_environment.h"
#include "shader_recompiler/frontend/ampere/renderer_spirv_bridge.h"

namespace Vulkan {

// Scalar compiler inputs read from Settings::values once per dispatch.
struct NativeComputeCompileSettings {
    bool disable_loop_safety_checks{};
    bool renderer_debug{};
    bool rescale_hack{};
    u32 resolution_up_scale{};
    u32 resolution_down_shift{};
    u32 resolution_up_factor_bits{};
    u32 resolution_down_factor_bits{};
    bool resolution_active{};

    bool operator==(const NativeComputeCompileSettings&) const noexcept = default;
};

// Diagnostic outcome of one lookup or insertion. It never changes caching
// behavior; the caller uses it for bounded console diagnostics only.
enum class NativeComputeCacheLookup : u8 {
    Hit,
    KeyMismatch,
    ReplayMismatch,
    CaptureFailed,
};

enum class NativeComputeCacheStore : u8 {
    Stored,
    TraceInvalid,
    TooLarge,
    CaptureFailed,
};

// Successful native Compute SPIR-V is cached on the GPU-owner thread only
// when the exact shader image, QMD mask, compiler settings and replayed
// environment reads are unchanged. Four fixed slots cover the active native
// shaders without dynamic allocation or eviction bookkeeping. A mismatch,
// allocation failure or exception always falls through to the normal
// compiler; all later resource, image, descriptor and write-commit checks
// still run.
class NativeComputeCompileCache final {
public:
    using Result = Shader::Ampere::NativeSpirvResult;
    static constexpr std::size_t kCacheSlots = 4;

    // The returned pointer stays valid until the next Insert.
    [[nodiscard]] const Result* Find(
        Shader::Ampere::NativeMaxwellEnvironment& env,
        Shader::Ampere::NativeQmdComputeEnvironment& qmd_env,
        u32 qmd_enabled_cbuf_mask,
        const NativeComputeCompileSettings& settings,
        NativeComputeCacheLookup* outcome = nullptr) {
        const auto& image = env.Image();
        ScalarState scalars{};
        if (!ScalarState::Capture(env, settings, &scalars)) {
            if (outcome) *outcome = NativeComputeCacheLookup::CaptureFailed;
            return nullptr;
        }
        bool key_matched{};
        for (auto& slot : entries_) {
            if (!slot || slot->qmd_enabled_cbuf_mask != qmd_enabled_cbuf_mask ||
                !SameImage(slot->image, image) || !(slot->scalars == scalars))
                continue;
            key_matched = true;
            if (!qmd_env.MatchesCompileInputTrace(slot->trace)) continue;
            if (outcome) *outcome = NativeComputeCacheLookup::Hit;
            return &slot->compiled;
        }
        if (outcome)
            *outcome = key_matched ? NativeComputeCacheLookup::ReplayMismatch
                                   : NativeComputeCacheLookup::KeyMismatch;
        return nullptr;
    }

    [[nodiscard]] NativeComputeCacheStore Insert(
        Shader::Ampere::NativeMaxwellEnvironment& env,
        u32 qmd_enabled_cbuf_mask,
        const NativeComputeCompileSettings& settings,
        Shader::Ampere::NativeQmdCompileInputTrace trace,
        const Result& compiled) {
        if (!trace.valid) return NativeComputeCacheStore::TraceInvalid;
        const auto& image = env.Image();
        if (compiled.words.size() > kMaxCachedSpirvWords ||
            image.code.size() > kMaxCachedImageWords)
            return NativeComputeCacheStore::TooLarge;
        ScalarState scalars{};
        if (!ScalarState::Capture(env, settings, &scalars))
            return NativeComputeCacheStore::CaptureFailed;
        Entry entry;
        entry.image = image;
        entry.qmd_enabled_cbuf_mask = qmd_enabled_cbuf_mask;
        entry.scalars = scalars;
        entry.trace = std::move(trace);
        entry.compiled = compiled;
        for (auto& slot : entries_) {
            if (!slot) {
                slot.emplace(std::move(entry));
                return NativeComputeCacheStore::Stored;
            }
        }
        entries_[next_replace_].emplace(std::move(entry));
        next_replace_ = (next_replace_ + 1) % entries_.size();
        return NativeComputeCacheStore::Stored;
    }

private:
    struct ScalarState {
        // Stage, start address, native/proprietary flags and viewport
        // state are fixed by CreateComputeOwned/image or never read for
        // Compute. Keep only live compiler-visible environment values.
        u32 texture_bound_buffer{};
        u32 local_memory_size{};
        u32 local_memory_high_size{};
        u32 shared_memory_size{};
        std::array<u32, 3> workgroup_size{};
        bool hle_macro_state{};
        NativeComputeCompileSettings settings{};

        bool operator==(const ScalarState&) const noexcept = default;

        static bool Capture(Shader::Ampere::NativeMaxwellEnvironment& env,
                            const NativeComputeCompileSettings& settings,
                            ScalarState* out) {
            try {
                ScalarState state;
                state.texture_bound_buffer = env.TextureBoundBuffer();
                state.local_memory_size = env.LocalMemorySize();
                state.local_memory_high_size = env.LocalMemoryHighSize();
                state.shared_memory_size = env.SharedMemorySize();
                state.workgroup_size = env.WorkgroupSize();
                state.hle_macro_state = env.HasHLEMacroState();
                state.settings = settings;
                *out = state;
                return true;
            } catch (...) {
                return false;
            }
        }
    };

    struct Entry {
        Shader::Ampere::MaxwellShaderImage image{};
        u32 qmd_enabled_cbuf_mask{};
        ScalarState scalars{};
        Shader::Ampere::NativeQmdCompileInputTrace trace{};
        Result compiled{};
    };

    static bool SameImage(const Shader::Ampere::MaxwellShaderImage& a,
                          const Shader::Ampere::MaxwellShaderImage& b) {
        return a.status == b.status &&
               a.lowering_status == b.lowering_status &&
               a.failed_native_offset == b.failed_native_offset &&
               a.consumed_native_bytes == b.consumed_native_bytes &&
               a.first_instruction_address == b.first_instruction_address &&
               a.instruction_end_address == b.instruction_end_address &&
               a.cached_highest_address == b.cached_highest_address &&
               a.diagnostic_cache_key == b.diagnostic_cache_key &&
               a.native_stage == b.native_stage &&
               a.required_texture_buffer == b.required_texture_buffer &&
               a.code == b.code;
    }

    static constexpr std::size_t kMaxCachedSpirvWords = 256 * 1024;
    static constexpr std::size_t kMaxCachedImageWords = 64 * 1024;
    std::array<std::optional<Entry>, kCacheSlots> entries_{};
    std::size_t next_replace_{};
};

} // namespace Vulkan
