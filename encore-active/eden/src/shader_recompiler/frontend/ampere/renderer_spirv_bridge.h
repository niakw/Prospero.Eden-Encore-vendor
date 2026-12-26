// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Explicit, opt-in PS5 renderer-side compilation. This does NOT select
// a graphics pipeline, install a Vulkan module, or affect Switch 1 shaders.
#include <vector>
#include <string>
#include <optional>
#include <cstddef>
#include <cstdio>
#include <span>
#include "common/common_types.h"
#include "shader_recompiler/backend/bindings.h"
#include "shader_recompiler/shader_info.h"
#include "shader_recompiler/stage.h"
#include "shader_recompiler/frontend/ampere/native_atomic_span.h"

namespace Shader {
struct HostTranslateInfo;
struct Profile;
struct RuntimeInfo;
}
namespace Shader::Ampere {
class NativeMaxwellEnvironment;

// A complete, owned SPIR-V module only; never retain the guest memory,
// CFG, IR pools or borrowed runtime-info beyond a single compiler call.
enum class NativeSpirvStatus : u8 {
    Ready,
    UnsupportedStage,
    InvalidImage,
    InactiveSession,
    CompilationFailed,
    InvalidModule,
};
struct NativeSpirvResult {
    NativeSpirvStatus status{NativeSpirvStatus::InvalidImage};
    std::vector<u32> words{};
    // GraphicsPipeline needs resource descriptors and the cumulative binding
    // index after each emitted shader; SPIR-V alone is insufficient.
    std::optional<Shader::Info> info{};
    Shader::Backend::Bindings next_bindings{};
    std::optional<Shader::Stage> stage{};
    // Compile-proven immediate atomic spans. Empty means no atomics.
    // The QMD3 resource owner checks each span against the real live
    // buffer length AFTER compiling and BEFORE returning a bindable plan.
    std::vector<NativeAtomicSpan> native_atomic_spans{};
    // Exact rejection reason for diagnostics; never part of pipeline identity.
    std::string diagnostic{};
    // Bit i: every IR storage access to SSBO slot i is a runtime-guarded
    // storage atomic. Only such slots may bind a clean null QMD record.
    u64 native_guarded_only_storage{};
    [[nodiscard]] bool PipelineMetadataReady() const noexcept {
        return Ready() && info.has_value() && stage.has_value() &&
               (*stage == Shader::Stage::VertexB || *stage == Shader::Stage::Fragment);
    }
    [[nodiscard]] bool ComputeMetadataReady() const noexcept {
        return Ready() && info.has_value() && stage == Shader::Stage::Compute;
    }
    [[nodiscard]] bool Ready() const noexcept {
        return status == NativeSpirvStatus::Ready && !words.empty();
    }
};

// Validate the fixed five-word SPIR-V module header. SPIR-V and Vulkan do
// not limit the total module word count, so large valid modules are not
// refused here. On failure, diagnostic (when non-null) receives a short,
// bounded description with size, magic, version, bound and schema.
[[nodiscard]] inline bool ValidateNativeSpirvModuleHeader(
    std::span<const u32> words, std::string* diagnostic = nullptr) {
    constexpr u32 magic_number = 0x07230203U;
    const u32 magic = words.size() > 0 ? words[0] : 0U;
    const u32 version = words.size() > 1 ? words[1] : 0U;
    const u32 bound = words.size() > 3 ? words[3] : 0U;
    const u32 schema = words.size() > 4 ? words[4] : 0U;
    if (words.size() > 5 && magic == magic_number && bound != 0) {
        return true;
    }
    if (diagnostic) {
        char text[160];
        std::snprintf(text, sizeof(text),
                      "invalid SPIR-V module header size=%zu magic=0x%08x "
                      "version=0x%08x bound=0x%08x schema=0x%08x",
                      static_cast<std::size_t>(words.size()),
                      static_cast<unsigned>(magic),
                      static_cast<unsigned>(version),
                      static_cast<unsigned>(bound),
                      static_cast<unsigned>(schema));
        *diagnostic = text;
    }
    return false;
}

// Call only from an explicitly identified NS2 graphics session after the
// NS2 GPU mapping and shader SPH have been captured and verified.
// Only a fully specified standalone VertexB or Fragment stage can be compiled.
// The actual caller must provide its real pipeline RuntimeInfo, profile and
// host metadata; compiling does not publish a VkShaderModule or VkPipeline.
// VertexA requires merge with VertexB; tessellation/geometry require stage
// interfaces; compute has a separate QMD path. All remain fail-closed.
[[nodiscard]] NativeSpirvResult CompileReviewedNativeGraphicsSpirv(
    NativeMaxwellEnvironment& env,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    bool exits_to_dispatcher = false,
    Shader::Backend::Bindings initial_bindings = {});

// Compile a genuine two-program vertex pipeline. The caller must supply
// both owned, stage-matched environments and the real runtime pipeline
// metadata. Unmerged VertexA may never escape as an independent module.
[[nodiscard]] NativeSpirvResult CompileReviewedNativeMergedVertexSpirv(
    NativeMaxwellEnvironment& vertex_a,
    NativeMaxwellEnvironment& vertex_b,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Backend::Bindings initial_bindings = {});

// Stage-specific native Compute shader module; caller owns the true QMD
// workgroup and resource environment. This compiles SPIR-V only, and does
// NOT create/bind/submit a Vulkan compute pipeline.
[[nodiscard]] NativeSpirvResult CompileReviewedNativeComputeSpirv(
    NativeMaxwellEnvironment& env,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    Shader::Backend::Bindings initial_bindings = {},
    u32 qmd_enabled_cbuf_mask = 0xffU);

// Keep the original vertex-only API strict for existing research callers.
[[nodiscard]] NativeSpirvResult CompileReviewedNativeVertexSpirv(
    NativeMaxwellEnvironment& env,
    const Shader::HostTranslateInfo& host_info,
    const Shader::Profile& profile,
    const Shader::RuntimeInfo& runtime_info,
    bool exits_to_dispatcher = false);
} // namespace Shader::Ampere
