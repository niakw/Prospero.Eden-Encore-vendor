// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <optional>
#include <type_traits>

#include "common/common_types.h"
#include "shader_recompiler/shader_info.h"
#include "video_core/memory_manager.h"
#include "video_core/surface.h"
#include "video_core/texture_cache/format_lookup_table.h"
#include "video_core/textures/texture.h"

namespace VideoCommon {

/// Bound constant buffer range passed to handle program evaluators.
struct CbufBinding {
    GPUVAddr address{};
    u32 size{};
};

template <typename CbufAddress>
GPUVAddr ResolveCbufWordAddress(CbufAddress&& cbuf_address, u32 index, u32 offset,
                                u32 word_size = sizeof(u32)) {
    const auto binding{cbuf_address(index)};
    if constexpr (std::is_same_v<std::decay_t<decltype(binding)>, CbufBinding>) {
        if (binding.address == 0 || offset > binding.size || binding.size - offset < word_size) {
            return 0;
        }
        return binding.address + offset;
    } else {
        return binding != 0 ? binding + offset : GPUVAddr{};
    }
}

/// The address of storage buffer `binding` of a shader as its descriptor in a constant buffer gives
/// it; 0 when it has none. storage_alignment is the host storage buffer offset alignment: storage
/// offsets in a handle program are relative to the buffer address aligned down to it, which is
/// also where the buffer cache binds the buffer.
template <typename Memory, typename CbufAddress>
GPUVAddr StorageBufferBase(const Shader::Info& info, u32 binding, Memory& gpu_memory,
                           CbufAddress& cbuf_address, u64 storage_alignment) {
    if (binding >= info.storage_buffers_descriptors.size()) {
        return 0;
    }
    const auto& descriptor{info.storage_buffers_descriptors[binding]};
    const GPUVAddr descriptor_addr{ResolveCbufWordAddress(
        cbuf_address, descriptor.cbuf_index, descriptor.cbuf_offset, sizeof(u64))};
    if (descriptor_addr == 0) {
        return 0;
    }
    const GPUVAddr base{gpu_memory.template Read<u64>(descriptor_addr)};
    return base & ~(GPUVAddr{(std::max)(storage_alignment, u64{1})} - 1);
}

// BEGIN handle program TIC guard
// Draw-time handle programs compute the TIC/TSC handle per draw. The shader
// pipeline is compiled with provisional sampled image metadata: the declared
// instruction type, floating-point texels, and the instruction MSAA/depth
// flags. Before any view is published, the live synchronized TIC entry must
// agree with that compiled metadata. A mismatch rejects the draw instead of
// binding an incompatible view.

[[nodiscard]] inline bool HandleProgramTextureTypeMatches(
    Shader::TextureType reflected, const Tegra::Texture::TICEntry& tic) {
    using TicType = Tegra::Texture::TextureType;
    const auto type = tic.texture_type.Value();
    switch (reflected) {
    case Shader::TextureType::Color1D:
        return type == TicType::Texture1D;
    case Shader::TextureType::ColorArray1D:
        return type == TicType::Texture1DArray;
    case Shader::TextureType::Color2D:
    case Shader::TextureType::Color2DRect:
        return (type == TicType::Texture2D ||
                type == TicType::Texture2DNoMipmap) &&
               bool(tic.normalized_coords) ==
                   (reflected == Shader::TextureType::Color2D);
    case Shader::TextureType::ColorArray2D:
        return type == TicType::Texture2DArray;
    case Shader::TextureType::Color3D:
        return type == TicType::Texture3D;
    case Shader::TextureType::ColorCube:
        return type == TicType::TextureCubemap;
    case Shader::TextureType::ColorArrayCube:
        return type == TicType::TextureCubeArray;
    case Shader::TextureType::Buffer:
        return type == TicType::Texture1DBuffer;
    default:
        return false;
    }
}

[[nodiscard]] inline bool HandleProgramTextureDescriptorMatches(
    const Shader::TextureDescriptor& desc, Tegra::Texture::TICEntry tic) {
    Tegra::Texture::NormalizeEmptyTexture(tic);
    if (!HandleProgramTextureTypeMatches(desc.type, tic)) {
        return false;
    }
    const bool tic_msaa =
        tic.msaa_mode.Value() != Tegra::Texture::MsaaMode::Msaa1x1;
    if (desc.is_multisample != tic_msaa) {
        return false;
    }
    const auto format{VideoCommon::PixelFormatFromTextureInfo(
        tic.format, tic.r_type, tic.g_type, tic.b_type, tic.a_type,
        tic.srgb_conversion)};
    using VideoCore::Surface::PixelFormat;
    using VideoCore::Surface::SurfaceType;
    if (format == PixelFormat::Invalid) {
        return false;
    }
    const auto surface_type{VideoCore::Surface::GetFormatType(format)};
    if (desc.is_depth && surface_type != SurfaceType::Depth &&
        surface_type != SurfaceType::DepthStencil) {
        return false;
    }
    const bool is_integer{
        !desc.is_depth && VideoCore::Surface::IsPixelFormatInteger(format)};
    return desc.is_integer == is_integer;
}

[[nodiscard]] inline bool HandleProgramTextureBufferMatches(
    Tegra::Texture::TICEntry tic) {
    Tegra::Texture::NormalizeEmptyTexture(tic);
    if (tic.texture_type.Value() != Tegra::Texture::TextureType::Texture1DBuffer ||
        tic.msaa_mode.Value() != Tegra::Texture::MsaaMode::Msaa1x1) {
        return false;
    }
    const auto format{VideoCommon::PixelFormatFromTextureInfo(
        tic.format, tic.r_type, tic.g_type, tic.b_type, tic.a_type,
        tic.srgb_conversion)};
    if (format == VideoCore::Surface::PixelFormat::Invalid) {
        return false;
    }
    if (VideoCore::Surface::GetFormatType(format) !=
        VideoCore::Surface::SurfaceType::ColorTexture) {
        return false;
    }
    return !VideoCore::Surface::IsPixelFormatInteger(format);
}

template <typename TextureCache, typename Descriptor>
[[nodiscard]] inline bool ValidateHandleProgramTexture(
    TextureCache& texture_cache, const Descriptor& desc, u32 raw,
    bool via_header_index, bool compute) {
    if (raw == ~u32{0}) {
        return false;
    }
    const u32 tic_index{Tegra::Texture::TexturePair(raw, via_header_index).first};
    const auto tic{texture_cache.ReadImageTableEntry(tic_index, compute)};
    if (!tic) {
        return false;
    }
    using Reflected = std::remove_cvref_t<Descriptor>;
    if constexpr (std::is_same_v<Reflected, Shader::TextureDescriptor>) {
        return HandleProgramTextureDescriptorMatches(desc, *tic);
    } else if constexpr (std::is_same_v<Reflected, Shader::TextureBufferDescriptor>) {
        return HandleProgramTextureBufferMatches(*tic);
    } else {
        // Storage images remain rejected at compile time; reject stale cached
        // descriptors too instead of binding an unvalidated storage view.
        return false;
    }
}
// END handle program TIC guard

/// The texture handle a shader computes from constant buffer and storage buffer words
/// (Shader::Info::handle_programs), evaluated for each draw. cbuf_address(index) is the bound
/// constant buffer range, 0 when none is bound. element is the descriptor array element, for a
/// program computing one handle per element.
template <typename Memory, typename CbufAddress>
u32 EvaluateTextureHandle(const Shader::Info& info, u32 program, Memory& gpu_memory,
                          CbufAddress&& cbuf_address, u64 storage_alignment, u32 element = 0) {
    // A missing or malformed program has no texture identity. Return an
    // out-of-range raw handle instead of TIC/TSC zero, so the view and sampler
    // tables resolve it to the NULL resources rather than an unrelated slot.
    constexpr u32 failed_handle = ~u32{0};
    if (program >= info.handle_programs.size()) {
        return failed_handle;
    }
    return Shader::EvaluateHandleProgram(
               info.handle_programs[program],
               [&](u32 index, u32 offset) -> u32 {
                   const GPUVAddr addr{
                       ResolveCbufWordAddress(cbuf_address, index, offset)};
                   return addr != 0 ? gpu_memory.template Read<u32>(addr) : 0U;
               },
               [&](u32 binding, u32 offset) -> u32 {
                   const GPUVAddr base{StorageBufferBase(info, binding, gpu_memory, cbuf_address,
                                                         storage_alignment)};
                   return base != 0 ? gpu_memory.template Read<u32>(base + offset) : 0U;
               },
               element)
        .value_or(failed_handle);
}

} // namespace VideoCommon
