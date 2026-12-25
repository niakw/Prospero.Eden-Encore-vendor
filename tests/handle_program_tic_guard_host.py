#!/usr/bin/env python3
"""Exercise the exact draw-time handle program TIC guard on host.

The guard block is extracted from shader_handle_program.h and compiled with the
real texture.h (normalized empty TIC helper) plus minimal Shader::Texture*
descriptors and VideoCore::Surface format classification stubs. No GPU,
guest firmware or PS5 console behavior is claimed.
"""
import pathlib
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
header = (root / "encore-active/eden/src/video_core/shader_handle_program.h").read_text()
texture_header = (root / "encore-active/eden/src/video_core/textures/texture.h").read_text()
guard = header[header.index("// BEGIN handle program TIC guard"):
               header.index("// END handle program TIC guard")]
assert "HandleProgramTextureTypeMatches" in guard
assert "HandleProgramTextureDescriptorMatches" in guard
assert "HandleProgramTextureBufferMatches" in guard
assert "ValidateHandleProgramTexture" in guard
assert "raw == ~u32{0}" in guard
assert "NormalizeEmptyTexture(tic)" in guard
assert "inline void NormalizeEmptyTexture(TICEntry& entry) noexcept" in texture_header

cpp = r"""
#include <cassert>
#include <cstdint>
#include <optional>
#include <type_traits>

#include "video_core/textures/texture.h"

using u32 = std::uint32_t;

namespace VideoCore::Surface {
enum class PixelFormat {
    Invalid,
    R8G8B8A8Unorm,
    R32Uint,
    D32Float,
};
enum class SurfaceType {
    ColorTexture,
    Depth,
    DepthStencil,
};
inline SurfaceType GetFormatType(PixelFormat format) {
    return format == PixelFormat::D32Float ? SurfaceType::Depth : SurfaceType::ColorTexture;
}
inline bool IsPixelFormatInteger(PixelFormat format) {
    return format == PixelFormat::R32Uint;
}
} // namespace VideoCore::Surface

namespace Shader {
enum class TextureType : u32 {
    Color1D,
    ColorArray1D,
    Color2D,
    ColorArray2D,
    Color3D,
    ColorCube,
    ColorArrayCube,
    Buffer,
    Color2DRect,
};
struct TextureDescriptor {
    TextureType type{};
    bool is_depth{};
    bool is_multisample{};
    bool is_integer{};
    u32 handle_program{~0U};
};
struct TextureBufferDescriptor {
    u32 handle_program{~0U};
};
struct ImageDescriptor {
    u32 handle_program{~0U};
};
struct ImageBufferDescriptor {
    u32 handle_program{~0U};
};
} // namespace Shader

namespace VideoCommon {
inline VideoCore::Surface::PixelFormat PixelFormatFromTextureInfo(
    Tegra::Texture::TextureFormat format, Tegra::Texture::ComponentType red,
    Tegra::Texture::ComponentType, Tegra::Texture::ComponentType,
    Tegra::Texture::ComponentType, bool) noexcept {
    using Tegra::Texture::ComponentType;
    using Tegra::Texture::TextureFormat;
    if (format == TextureFormat::Z32 || format == TextureFormat::Z24S8) {
        return VideoCore::Surface::PixelFormat::D32Float;
    }
    if (format == TextureFormat::R32 &&
        (red == ComponentType::UINT || red == ComponentType::SINT)) {
        return VideoCore::Surface::PixelFormat::R32Uint;
    }
    if (format == TextureFormat::A8B8G8R8 || format == TextureFormat::R32) {
        return VideoCore::Surface::PixelFormat::R8G8B8A8Unorm;
    }
    return VideoCore::Surface::PixelFormat::Invalid;
}

__GUARD__
} // namespace VideoCommon

using namespace Tegra::Texture;

struct FakeTextureCache {
    std::optional<TICEntry> entry;
    u32 expected_index{};
    bool last_compute{};

    std::optional<TICEntry> ReadImageTableEntry(u32 index, bool compute) {
        last_compute = compute;
        if (index != expected_index) {
            return std::nullopt;
        }
        return entry;
    }
};

TICEntry MakeTic(TextureType type, TextureFormat format = TextureFormat::A8B8G8R8,
                 bool normalized = true, MsaaMode msaa = MsaaMode::Msaa1x1,
                 ComponentType component = ComponentType::UNORM) {
    TICEntry entry{};
    entry.format.Assign(format);
    entry.r_type.Assign(component);
    entry.g_type.Assign(component);
    entry.b_type.Assign(component);
    entry.a_type.Assign(component);
    entry.address_low = 0x1000;
    entry.texture_type.Assign(type);
    entry.normalized_coords.Assign(normalized ? 1 : 0);
    entry.msaa_mode.Assign(msaa);
    return entry;
}

Shader::TextureDescriptor MakeDesc(Shader::TextureType type) {
    Shader::TextureDescriptor desc{};
    desc.type = type;
    return desc;
}

int main() {
    using namespace VideoCommon;
    using Shader::TextureType;

    FakeTextureCache cache;
    cache.expected_index = 5;
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture2D);

    // Basic graphics and compute lookups, including the compute-table selector.
    auto desc = MakeDesc(TextureType::Color2D);
    assert(ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    assert(!cache.last_compute);
    assert(ValidateHandleProgramTexture(cache, desc, 5U, false, true));
    assert(cache.last_compute);
    assert(ValidateHandleProgramTexture(cache, desc, 5U, true, false));
    // Header-indexed raw handles use the same index for the TIC lookup.
    cache.expected_index = 7;
    assert(ValidateHandleProgramTexture(cache, desc, 7U, true, false));
    cache.expected_index = 5;

    // Failed program sentinel and missing table entries reject before binding.
    cache.expected_index = 0xFFFFF;
    assert(!ValidateHandleProgramTexture(cache, desc, ~u32{0}, false, false));
    assert(!ValidateHandleProgramTexture(cache, desc, ~u32{0}, true, false));
    cache.expected_index = 5;
    assert(!ValidateHandleProgramTexture(cache, desc, 6U, false, false));

    // Reflected dimension must match the live TIC type and rect flag.
    const auto CheckType = [&](Shader::TextureType reflected, Tegra::Texture::TextureType tic_type,
                               bool normalized, bool expect) {
        cache.entry = MakeTic(tic_type, Tegra::Texture::TextureFormat::A8B8G8R8, normalized);
        assert(ValidateHandleProgramTexture(cache, MakeDesc(reflected), 5U, false, false) == expect);
    };
    CheckType(TextureType::Color1D, Tegra::Texture::TextureType::Texture1D, false, true);
    CheckType(TextureType::Color1D, Tegra::Texture::TextureType::Texture2D, true, false);
    CheckType(TextureType::ColorArray1D, Tegra::Texture::TextureType::Texture1DArray, true, true);
    CheckType(TextureType::Color2D, Tegra::Texture::TextureType::Texture2D, true, true);
    CheckType(TextureType::Color2D, Tegra::Texture::TextureType::Texture2D, false, false);
    CheckType(TextureType::Color2D, Tegra::Texture::TextureType::Texture2DNoMipmap, true, true);
    CheckType(TextureType::Color2DRect, Tegra::Texture::TextureType::Texture2D, false, true);
    CheckType(TextureType::Color2DRect, Tegra::Texture::TextureType::Texture2D, true, false);
    CheckType(TextureType::ColorArray2D, Tegra::Texture::TextureType::Texture2DArray, false, true);
    CheckType(TextureType::Color3D, Tegra::Texture::TextureType::Texture3D, false, true);
    CheckType(TextureType::ColorCube, Tegra::Texture::TextureType::TextureCubemap, false, true);
    CheckType(TextureType::ColorArrayCube, Tegra::Texture::TextureType::TextureCubeArray, false, true);
    CheckType(TextureType::Buffer, Tegra::Texture::TextureType::Texture1DBuffer, false, true);
    CheckType(TextureType::Color2D, static_cast<Tegra::Texture::TextureType>(9), true, false);
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture2D);
    desc = MakeDesc(static_cast<Shader::TextureType>(99));
    assert(!ValidateHandleProgramTexture(cache, desc, 5U, false, false));

    // MSAA bit must match the live TIC MSAA mode.
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture2D, Tegra::Texture::TextureFormat::A8B8G8R8,
                          true, MsaaMode::Msaa2x2);
    desc = MakeDesc(TextureType::Color2D);
    desc.is_multisample = true;
    assert(ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    desc.is_multisample = false;
    assert(!ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture2D);
    desc.is_multisample = false;
    assert(ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    desc.is_multisample = true;
    assert(!ValidateHandleProgramTexture(cache, desc, 5U, false, false));

    // Depth-compare reflection requires a depth TIC; normal depth sampling stays float.
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture2D, Tegra::Texture::TextureFormat::Z32);
    desc = MakeDesc(TextureType::Color2D);
    desc.is_depth = true;
    desc.is_integer = false;
    assert(ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    desc.is_integer = true;
    assert(!ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    desc.is_depth = false;
    desc.is_integer = false;
    assert(ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture2D);
    desc.is_depth = true;
    assert(!ValidateHandleProgramTexture(cache, desc, 5U, false, false));

    // Provisional integer flag must match the format classification.
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture2D, Tegra::Texture::TextureFormat::R32,
                          true, MsaaMode::Msaa1x1, ComponentType::UINT);
    desc = MakeDesc(TextureType::Color2D);
    desc.is_integer = true;
    assert(ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    desc.is_integer = false;
    assert(!ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    desc.is_depth = true;
    desc.is_integer = false;
    assert(!ValidateHandleProgramTexture(cache, desc, 5U, false, false));

    // Invalid TIC formats reject instead of defaulting to a color view.
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture2D,
                          static_cast<Tegra::Texture::TextureFormat>(0x7f));
    desc = MakeDesc(TextureType::Color2D);
    assert(!ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture2D, Tegra::Texture::TextureFormat{});
    assert(!ValidateHandleProgramTexture(cache, desc, 5U, false, false));

    // Empty and header-only TICs normalize to the same 2D null texture as compilation.
    cache.entry = Tegra::Texture::TICEntry{};
    desc = MakeDesc(TextureType::Color2D);
    assert(ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    desc.type = TextureType::Color1D;
    assert(!ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    Tegra::Texture::TICEntry header_only{};
    header_only.width_minus_one.Assign(7);
    cache.entry = header_only;
    desc.type = TextureType::Color2D;
    assert(ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    desc.type = TextureType::Color1D;
    assert(!ValidateHandleProgramTexture(cache, desc, 5U, false, false));
    Tegra::Texture::NormalizeEmptyTexture(header_only);
    assert(header_only.format.Value() == Tegra::Texture::TextureFormat::A8B8G8R8);
    assert(header_only.r_type.Value() == Tegra::Texture::ComponentType::UNORM);
    assert(header_only.texture_type.Value() == Tegra::Texture::TextureType::Texture2D);
    assert(header_only.normalized_coords != 0);

    // Texel buffers require a non-MSAA, non-integer, color 1D buffer TIC.
    Shader::TextureBufferDescriptor buffer_desc{};
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture1DBuffer, Tegra::Texture::TextureFormat::A8B8G8R8, false);
    assert(ValidateHandleProgramTexture(cache, buffer_desc, 5U, false, true));
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture2D, Tegra::Texture::TextureFormat::A8B8G8R8, false);
    assert(!ValidateHandleProgramTexture(cache, buffer_desc, 5U, false, true));
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture1DBuffer, Tegra::Texture::TextureFormat::A8B8G8R8, false,
                          MsaaMode::Msaa2x2);
    assert(!ValidateHandleProgramTexture(cache, buffer_desc, 5U, false, true));
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture1DBuffer, Tegra::Texture::TextureFormat::R32, false,
                          MsaaMode::Msaa1x1, ComponentType::UINT);
    assert(!ValidateHandleProgramTexture(cache, buffer_desc, 5U, false, true));
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture1DBuffer, Tegra::Texture::TextureFormat::Z32, false);
    assert(!ValidateHandleProgramTexture(cache, buffer_desc, 5U, false, true));
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture1DBuffer,
                          static_cast<Tegra::Texture::TextureFormat>(0x7f), false);
    assert(!ValidateHandleProgramTexture(cache, buffer_desc, 5U, false, true));

    // Storage images must never pass the sampled-image guard.
    cache.entry = MakeTic(Tegra::Texture::TextureType::Texture2D);
    assert(!ValidateHandleProgramTexture(cache, Shader::ImageDescriptor{}, 5U, false, false));
    assert(!ValidateHandleProgramTexture(cache, Shader::ImageBufferDescriptor{}, 5U, false, true));
}
"""
cpp = cpp.replace("__GUARD__", guard)
with tempfile.TemporaryDirectory() as temp:
    temp = pathlib.Path(temp)
    (temp / "common").mkdir()
    (temp / "common/assert.h").write_text(
        "#pragma once\n#include <cassert>\n#define ASSERT(a) assert(a)\n")
    (temp / "test.cpp").write_text(cpp)
    subprocess.run([
        "c++", "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
        "-fsanitize=undefined", "-fno-sanitize-recover=all",
        "-I", str(temp),
        "-I", str(root / "encore-active/eden/src"),
        str(temp / "test.cpp"), "-o", str(temp / "test")], check=True)
    subprocess.run([str(temp / "test")], check=True)
print("HANDLE_PROGRAM_TIC_GUARD_HOST_PASS accepted=10 rejected=16 normalized_empty=1")
