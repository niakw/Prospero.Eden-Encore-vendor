// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "common/assert.h"
#include "common/common_types.h"
#include "shader_recompiler/frontend/ir/type.h"
#include "shader_recompiler/varying_state.h"

#include <boost/container/small_vector.hpp>
#include <boost/container/static_vector.hpp>

namespace Shader {

enum class ReplaceConstant : u32 {
    BaseInstance,
    BaseVertex,
    DrawID,
};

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
constexpr u32 NUM_TEXTURE_TYPES = 9;

/// Constant buffer index marking a texture handle that the shader receives as a vertex attribute
/// instead of reading it from a constant buffer. The host supplies the handle of each draw run.
constexpr u32 ATTRIBUTE_HANDLE_CBUF_INDEX = 0xFFFF;
// A bindless handle fully folded in guest IR is a raw TIC/TSC word, not
// a byte address. Reuse the existing descriptor identity without adding an ABI field.
constexpr u32 IMMEDIATE_HANDLE_CBUF_INDEX = 0xFFFE;

enum class TexturePixelFormat {
    A8B8G8R8_UNORM,
    A8B8G8R8_SNORM,
    A8B8G8R8_SINT,
    A8B8G8R8_UINT,
    R5G6B5_UNORM,
    B5G6R5_UNORM,
    A1R5G5B5_UNORM,
    A2B10G10R10_UNORM,
    A2B10G10R10_UINT,
    A2R10G10B10_UNORM,
    A1B5G5R5_UNORM,
    A5B5G5R1_UNORM,
    R8_UNORM,
    R8_SNORM,
    R8_SINT,
    R8_UINT,
    R16G16B16A16_FLOAT,
    R16G16B16A16_UNORM,
    R16G16B16A16_SNORM,
    R16G16B16A16_SINT,
    R16G16B16A16_UINT,
    B10G11R11_FLOAT,
    R32G32B32A32_UINT,
    BC1_RGBA_UNORM,
    BC2_UNORM,
    BC3_UNORM,
    BC4_UNORM,
    BC4_SNORM,
    BC5_UNORM,
    BC5_SNORM,
    BC7_UNORM,
    BC6H_UFLOAT,
    BC6H_SFLOAT,
    ASTC_2D_4X4_UNORM,
    B8G8R8A8_UNORM,
    R32G32B32A32_FLOAT,
    R32G32B32A32_SINT,
    R32G32_FLOAT,
    R32G32_SINT,
    R32_FLOAT,
    R16_FLOAT,
    R16_UNORM,
    R16_SNORM,
    R16_UINT,
    R16_SINT,
    R16G16_UNORM,
    R16G16_FLOAT,
    R16G16_UINT,
    R16G16_SINT,
    R16G16_SNORM,
    R32G32B32_FLOAT,
    A8B8G8R8_SRGB,
    R8G8_UNORM,
    R8G8_SNORM,
    R8G8_SINT,
    R8G8_UINT,
    R32G32_UINT,
    R16G16B16X16_FLOAT,
    R32_UINT,
    R32_SINT,
    ASTC_2D_8X8_UNORM,
    ASTC_2D_8X5_UNORM,
    ASTC_2D_5X4_UNORM,
    B8G8R8A8_SRGB,
    BC1_RGBA_SRGB,
    BC2_SRGB,
    BC3_SRGB,
    BC7_SRGB,
    A4B4G4R4_UNORM,
    G4R4_UNORM,
    ASTC_2D_4X4_SRGB,
    ASTC_2D_8X8_SRGB,
    ASTC_2D_8X5_SRGB,
    ASTC_2D_5X4_SRGB,
    ASTC_2D_5X5_UNORM,
    ASTC_2D_5X5_SRGB,
    ASTC_2D_10X8_UNORM,
    ASTC_2D_10X8_SRGB,
    ASTC_2D_6X6_UNORM,
    ASTC_2D_6X6_SRGB,
    ASTC_2D_10X6_UNORM,
    ASTC_2D_10X6_SRGB,
    ASTC_2D_10X5_UNORM,
    ASTC_2D_10X5_SRGB,
    ASTC_2D_10X10_UNORM,
    ASTC_2D_10X10_SRGB,
    ASTC_2D_12X10_UNORM,
    ASTC_2D_12X10_SRGB,
    ASTC_2D_12X12_UNORM,
    ASTC_2D_12X12_SRGB,
    ASTC_2D_8X6_UNORM,
    ASTC_2D_8X6_SRGB,
    ASTC_2D_6X5_UNORM,
    ASTC_2D_6X5_SRGB,
    E5B9G9R9_FLOAT,
    D32_FLOAT,
    D16_UNORM,
    X8_D24_UNORM,
    S8_UINT,
    D24_UNORM_S8_UINT,
    S8_UINT_D24_UNORM,
    D32_FLOAT_S8_UINT,
};

enum class ImageFormat : u32 {
    Typeless,
    R8_UINT,
    R8_SINT,
    R16_UINT,
    R16_SINT,
    R32_UINT,
    R32G32_UINT,
    R32G32B32A32_UINT,
};

enum class Interpolation {
    Smooth,
    Flat,
    NoPerspective,
};

struct ConstantBufferDescriptor {
    u32 index;
    u32 count;

    auto operator<=>(const ConstantBufferDescriptor&) const = default;
};

struct StorageBufferDescriptor {
    u32 cbuf_index;
    u32 cbuf_offset;
    u32 count;
    bool is_written;

    auto operator<=>(const StorageBufferDescriptor&) const = default;
};

struct TextureBufferDescriptor {
    bool has_secondary;
    u32 cbuf_index;
    u32 cbuf_offset;
    u32 shift_left;
    u32 secondary_cbuf_index;
    u32 secondary_cbuf_offset;
    u32 secondary_shift_left;
    u32 count;
    u32 size_shift;
    bool secondary_is_dynamic{};
    u32 primary_mask{~0U};
    u32 secondary_mask{~0U};
    u32 literal_bits{};
    /// Index in Info::handle_programs when the handle is computed at draw time (constant
    /// buffer and storage buffer words), ~0 when it is the constant buffer word above.
    u32 handle_program{~0U};

    auto operator<=>(const TextureBufferDescriptor&) const = default;
};
using TextureBufferDescriptors = boost::container::small_vector<TextureBufferDescriptor, 6>;

struct ImageBufferDescriptor {
    ImageFormat format;
    bool is_written;
    bool is_read;
    bool is_integer;
    u32 cbuf_index;
    u32 cbuf_offset;
    u32 count;
    u32 size_shift;
    u32 shift_left{};
    u32 primary_mask{~0U};
    u32 literal_bits{};
    /// Index in Info::handle_programs when the handle is computed at draw time (constant
    /// buffer and storage buffer words), ~0 when it is the constant buffer word above.
    u32 handle_program{~0U};
    // Storage image handles may be assembled from two CBUF words, just
    // like sampled handles. No sampler descriptor is allocated for them.
    bool has_secondary{};
    u32 secondary_cbuf_index{};
    u32 secondary_cbuf_offset{};
    u32 secondary_shift_left{};
    bool secondary_is_dynamic{};
    u32 secondary_mask{~0U};

    auto operator<=>(const ImageBufferDescriptor&) const = default;
};
using ImageBufferDescriptors = boost::container::small_vector<ImageBufferDescriptor, 2>;

struct TextureDescriptor {
    TextureType type;
    bool is_depth;
    bool is_multisample;
    bool is_integer;
    bool has_secondary;
    u32 cbuf_index;
    u32 cbuf_offset;
    u32 shift_left;
    u32 secondary_cbuf_index;
    u32 secondary_cbuf_offset;
    u32 secondary_shift_left;
    u32 count;
    u32 size_shift;
    bool secondary_is_dynamic{};
    u32 primary_mask{~0U};
    u32 secondary_mask{~0U};
    u32 literal_bits{};
    /// Index in Info::handle_programs when the handle is computed at draw time (constant
    /// buffer and storage buffer words), ~0 when it is the constant buffer word above.
    u32 handle_program{~0U};

    auto operator<=>(const TextureDescriptor&) const = default;
};
using TextureDescriptors = boost::container::small_vector<TextureDescriptor, 12>;

// Exact guest 32-bit handle algebra. The existing shift fields encode
// left shifts as 0..31, and right shifts as the high bit plus 1..31.
// Zero has a single encoding. Existing descriptor layouts are unchanged.
constexpr u32 TEXTURE_HANDLE_RIGHT_SHIFT = 0x80000000U;

[[nodiscard]] constexpr bool ValidTextureHandleShift(u32 shift) noexcept {
    return shift < 32 ||
           (shift > TEXTURE_HANDLE_RIGHT_SHIFT && shift <= TEXTURE_HANDLE_RIGHT_SHIFT + 31);
}

[[nodiscard]] constexpr int TextureHandleShiftDelta(u32 shift) noexcept {
    return shift < 32 ? static_cast<int>(shift)
                      : -static_cast<int>(shift & 31U);
}

// Keep the wide result for QMD's existing overflow rejection. Other
// renderers consume the same transform truncated to the guest word size.
[[nodiscard]] constexpr u64 TransformTextureHandleWordWide(u32 word, u32 mask,
                                                            u32 shift) noexcept {
    if (!ValidTextureHandleShift(shift)) return 0;
    const int delta = TextureHandleShiftDelta(shift);
    return delta < 0 ? u64{(word & mask) >> -delta} : u64{word & mask} << delta;
}

[[nodiscard]] constexpr u32 TransformTextureHandleWord(u32 word, u32 mask,
                                                        u32 shift) noexcept {
    return static_cast<u32>(TransformTextureHandleWordWide(word, mask, shift));
}

// A logical shift can discard bits even if another shift later restores
// the original displacement. Preserve that loss in the input mask.
constexpr void AppendTextureHandleShift(u32& mask, u32& shift, u32 extra,
                                         bool right = false) noexcept {
    if (!ValidTextureHandleShift(shift) || extra >= 32) {
        mask = 0;
        shift = 0;
        return;
    }
    const int delta = TextureHandleShiftDelta(shift) +
                      (right ? -static_cast<int>(extra) : static_cast<int>(extra));
    if (delta <= -32 || delta >= 32) {
        mask = 0;
        shift = 0;
        return;
    }
    if (delta < 0) {
        shift = TEXTURE_HANDLE_RIGHT_SHIFT | static_cast<u32>(-delta);
        mask &= ~0U << -delta;
    } else {
        shift = static_cast<u32>(delta);
        mask &= ~0U >> delta;
    }
}

constexpr void AppendTextureHandleMask(u32& mask, u32 shift, u32 output_mask) noexcept {
    if (!ValidTextureHandleShift(shift)) {
        mask = 0;
        return;
    }
    const int delta = TextureHandleShiftDelta(shift);
    mask &= delta < 0 ? output_mask << -delta : output_mask >> delta;
}

// A separate sampler word is fixed unless the compiler proved that both
// CBUF tables share the same index and stride. Use the same rule for all
// renderers and for the 64-bit, bounds-checked native QMD capture.
template <typename Descriptor, typename Offset>
[[nodiscard]] constexpr Offset SecondaryTextureHandleOffset(const Descriptor& desc,
                                                            Offset index_offset) noexcept {
    return static_cast<Offset>(desc.secondary_cbuf_offset) +
           (desc.secondary_is_dynamic ? index_offset : Offset{});
}

struct ImageDescriptor {
    TextureType type;
    ImageFormat format;
    bool is_written;
    bool is_read;
    bool is_integer;
    bool is_byte_addressed{};
    u32 cbuf_index;
    u32 cbuf_offset;
    u32 count;
    u32 size_shift;
    u32 shift_left{};
    u32 primary_mask{~0U};
    u32 literal_bits{};
    /// Index in Info::handle_programs when the handle is computed at draw time (constant
    /// buffer and storage buffer words), ~0 when it is the constant buffer word above.
    u32 handle_program{~0U};
    // Storage image handles may be assembled from two CBUF words, just
    // like sampled handles. No sampler descriptor is allocated for them.
    bool has_secondary{};
    u32 secondary_cbuf_index{};
    u32 secondary_cbuf_offset{};
    u32 secondary_shift_left{};
    bool secondary_is_dynamic{};
    u32 secondary_mask{~0U};

    auto operator<=>(const ImageDescriptor&) const = default;
};
using ImageDescriptors = boost::container::small_vector<ImageDescriptor, 4>;

/// Switch 2 (NVN) task and mesh programs: the sizes their mesh registers set and, for mesh
/// programs, the attribute (IR::Attribute index) held by each 128-byte line of a 32-element group
/// in the emulated stage buffer: per-vertex lines from the program's output map, per-primitive
/// lines from the pass-through geometry header bound with it, in attribute order.
struct MeshInfo {
    u32 payload_words{}; ///< Task output region / mesh input region, in 32-bit words
    u32 max_vertices{};
    u32 max_primitives{};
    u32 topology{}; ///< SET_MESH_SHADER_A output topology (0 = points, 1 = lines, 4 = triangles)
    boost::container::static_vector<u32, 136> vertex_lines;
    boost::container::static_vector<u32, 136> primitive_lines;

    /// Number of map bytes/vertex indices per primitive; zero for unknown topology.
    [[nodiscard]] u32 PrimitiveVertices() const noexcept {
        return topology == 0 ? 1U : topology == 1 ? 2U : topology == 4 ? 3U : 0U;
    }
};

struct Info {
    static constexpr size_t MAX_INDIRECT_CBUFS{14};
    static constexpr size_t MAX_CBUFS{18};
    static constexpr size_t MAX_COMPUTE_CBUFS{8};
    static constexpr size_t MAX_SSBOS{64};

    bool is_task{}; ///< Switch 2 task program (Stage::Task)
    bool is_mesh{}; ///< Switch 2 mesh program (Stage::Mesh)
    bool uses_workgroup_id{};
    bool uses_local_invocation_id{};
    bool uses_invocation_id{};
    bool uses_invocation_info{};
    bool uses_sample_mask{};
    bool uses_sample_id{};
    bool uses_is_helper_invocation{};
    bool uses_subgroup_invocation_id{};
    bool uses_subgroup_shuffles{};
    bool uses_quad_shuffles{};
    std::array<bool, 30> uses_patches{};

    std::array<Interpolation, 32> interpolation{};
    VaryingState loads;
    VaryingState stores;
    // The guest output map: the only outputs an indexed store may address.
    VaryingState indexed_stores;
    VaryingState passthrough;

    std::map<IR::Attribute, IR::Attribute> legacy_stores_mapping;

    bool loads_indexed_attributes{};

    std::array<bool, 8> stores_frag_color{};
    /// Components (bit 0 = R ... bit 3 = A) of each render target the fragment shader writes.
    std::array<u8, 8> frag_color_components{};
    bool stores_sample_mask{};
    bool stores_frag_depth{};

    bool loads_tess_level_outer{};
    bool loads_tess_level_inner{};
    bool stores_tess_level_outer{};
    bool stores_tess_level_inner{};

    bool stores_indexed_attributes{};

    bool stores_global_memory{};
    bool uses_local_memory{};

    bool uses_fp16{};
    bool uses_fp64{};
    bool uses_fp16_denorms_flush{};
    bool uses_fp16_denorms_preserve{};
    bool uses_fp32_denorms_flush{};
    bool uses_fp32_denorms_preserve{};
    bool uses_int8{};
    bool uses_int16{};
    bool uses_int64{};
    bool uses_image_1d{};
    bool uses_sampled_1d{};
    bool uses_sparse_residency{};
    bool uses_demote_to_helper_invocation{};
    bool uses_subgroup_vote{};
    bool uses_subgroup_mask{};
    bool uses_fswzadd{};
    bool uses_derivatives{};
    bool uses_typeless_image_reads{};
    bool uses_typeless_image_writes{};
    bool uses_image_buffers{};
    bool uses_shared_increment{};
    bool uses_shared_decrement{};
    bool uses_global_increment{};
    bool uses_global_decrement{};
    bool uses_atomic_f32_add{};
    bool uses_atomic_f16x2_add{};
    bool uses_atomic_f16x2_min{};
    bool uses_atomic_f16x2_max{};
    bool uses_atomic_f32x2_add{};
    bool uses_atomic_f32x2_min{};
    bool uses_atomic_f32x2_max{};
    bool uses_atomic_s32_min{};
    bool uses_atomic_s32_max{};
    bool uses_int64_bit_atomics{};
    bool uses_global_memory{};
    bool requires_coherent_global_memory{};
    bool uses_atomic_image_u32{};
    bool uses_shadow_lod{};
    bool uses_rescaling_uniform{};
    bool uses_cbuf_indirect{};
    bool uses_render_area{};

    IR::Type used_constant_buffer_types{};
    IR::Type used_storage_buffer_types{};
    IR::Type used_indirect_cbuf_types{};

    u32 constant_buffer_mask{};
    std::array<u32, MAX_CBUFS> constant_buffer_used_sizes{};
    // Statically addressed CBUF footprint. A dynamic-offset load widens
    // constant_buffer_used_sizes to the 64 KiB hardware window; this array
    // keeps the proven static extent so a smaller QMD CBUF can still bind.
    std::array<u32, MAX_CBUFS> constant_buffer_static_used_sizes{};
    u32 nvn_buffer_base{};
    std::bitset<16> nvn_buffer_used{};
    // A non-immediate CBUF0 index or offset conservatively sets every NVN
    // slot bit. Native QMD compute direct-route checks must not mistake
    // that coarse mask for sixteen missing reflected NVN descriptors.
    bool nvn_buffer_dynamic{};

    bool requires_layer_emulation{};
    IR::Attribute emulated_layer{};

    u32 used_clip_distances{};

    boost::container::static_vector<ConstantBufferDescriptor, MAX_CBUFS>
        constant_buffer_descriptors;
    boost::container::static_vector<StorageBufferDescriptor, MAX_SSBOS> storage_buffers_descriptors;
    TextureBufferDescriptors texture_buffer_descriptors;
    ImageBufferDescriptors image_buffer_descriptors;
    TextureDescriptors texture_descriptors;
    /// Texture handles the shader computes from constant buffer and storage buffer words, as
    /// programs over those words (see EvaluateHandleProgram), evaluated for each draw.
    std::vector<std::vector<u32>> handle_programs;
    ImageDescriptors image_descriptors;
};

// The NVN mask describes guest CBUF0 records, not the positions of those
// records in the deduplicated SSBO reflection vector.
[[nodiscard]] inline bool IsNvnStorageBufferUsed(const Info& info,
                                                const StorageBufferDescriptor& desc) {
    if (desc.count != 1 || desc.cbuf_index != 0 || desc.cbuf_offset < info.nvn_buffer_base)
        return false;
    const u32 offset = desc.cbuf_offset - info.nvn_buffer_base;
    const u32 slot = offset / 16U;
    return (offset & 15U) == 0 && slot < info.nvn_buffer_used.size() &&
           info.nvn_buffer_used.test(slot);
}

// Require every live NVN record to have exactly one reflected route.
// Unrelated direct SSBOs do not participate in this global selection.
[[nodiscard]] inline bool HasCompleteNvnStorageRoutes(const Info& info) {
    std::bitset<16> seen{};
    for (const auto& desc : info.storage_buffers_descriptors) {
        if (!IsNvnStorageBufferUsed(info, desc)) {
            continue;
        }
        const u32 slot = (desc.cbuf_offset - info.nvn_buffer_base) / 16U;
        if (seen.test(slot)) {
            return false;
        }
        seen.set(slot);
    }
    return seen.any() && seen == info.nvn_buffer_used;
}

// The native atomic path admits only the canonical compact NVN prefix.
// Its IR and live resource plan use flattened positions, but the mask
// describes hardware slot numbers. Keep the ordering proof for sparse masks.
[[nodiscard]] inline bool IsOrderedNvnStorageBinding(const Info& info, u32 binding) {
    if (binding >= info.storage_buffers_descriptors.size() ||
        (info.nvn_buffer_base & 15U) || info.nvn_buffer_base > 0x10000U - 16U) {
        return false;
    }
    u32 position{};
    for (u32 slot = 0; slot < info.nvn_buffer_used.size(); ++slot) {
        if (!info.nvn_buffer_used.test(slot)) {
            continue;
        }
        if (position >= info.storage_buffers_descriptors.size() ||
            slot > (0x10000U - 16U - info.nvn_buffer_base) / 16U) {
            return false;
        }
        const auto& desc = info.storage_buffers_descriptors[position];
        if (desc.count != 1 || desc.cbuf_index != 0 ||
            desc.cbuf_offset != info.nvn_buffer_base + slot * 16U) {
            return false;
        }
        if (position == binding) {
            // Reject a duplicate record, even if it is outside the prefix.
            for (u32 i = position + 1; i < info.storage_buffers_descriptors.size(); ++i) {
                const auto& other = info.storage_buffers_descriptors[i];
                if (other.cbuf_index == desc.cbuf_index &&
                    other.cbuf_offset == desc.cbuf_offset) {
                    return false;
                }
            }
            return true;
        }
        ++position;
    }
    return false;
}

// Native QMD3 compute shaders can place a singleton SSBO record at a static
// CBUF offset outside the stage's NVN slot table (for example CBUF0+0x10,
// 0x20 or 0x30). Authenticate it like an NVN record without pretending the
// NVN slot mask covers it: one 16-byte record in a declared/enabled bank,
// covered by the reflected CBUF footprint, with no duplicate route.
[[nodiscard]] inline bool IsDirectNativeQmdStorageBinding(const Info& info, u32 binding) {
    if (binding >= info.storage_buffers_descriptors.size()) return false;
    const auto& desc = info.storage_buffers_descriptors[binding];
    if (desc.count != 1 || desc.cbuf_index >= 8 ||
        !(info.constant_buffer_mask & (u32{1} << desc.cbuf_index)) ||
        (desc.cbuf_offset & 15U) || desc.cbuf_offset > 0x10000U - 16U ||
        info.constant_buffer_used_sizes[desc.cbuf_index] < desc.cbuf_offset + 16U)
        return false;
    if ((info.nvn_buffer_base & 15U) ||
        info.nvn_buffer_base > 0x10000U - 16U * 16U)
        return false;
    if (desc.cbuf_index == 0) {
        // Offsets inside the NVN slot table belong to the NVN mask route,
        // even when the mask omits that slot.
        const u32 table_end = info.nvn_buffer_base + 16U * 16U;
        if (desc.cbuf_offset >= info.nvn_buffer_base &&
            desc.cbuf_offset < table_end)
            return false;
        if (IsNvnStorageBufferUsed(info, desc)) return false;
    }
    bool declared = false;
    for (const auto& cbuf : info.constant_buffer_descriptors) {
        if (cbuf.count && cbuf.index <= desc.cbuf_index &&
            desc.cbuf_index - cbuf.index < cbuf.count) {
            declared = true;
            break;
        }
    }
    if (!declared) return false;
    for (u32 i = 0; i < info.storage_buffers_descriptors.size(); ++i) {
        if (i == binding) continue;
        const auto& other = info.storage_buffers_descriptors[i];
        if (other.cbuf_index == desc.cbuf_index &&
            other.cbuf_offset == desc.cbuf_offset)
            return false;
    }
    return true;
}

// Every reflected SSBO must be either a complete NVN slot-mask route or an
// authenticated direct QMD3 record, and every live NVN slot must be present.
[[nodiscard]] inline bool HasCompleteNativeQmdStorageRoutes(const Info& info) {
    if (info.storage_buffers_descriptors.empty()) return false;
    std::bitset<16> seen{};
    for (u32 i = 0; i < info.storage_buffers_descriptors.size(); ++i) {
        const auto& desc = info.storage_buffers_descriptors[i];
        if (IsNvnStorageBufferUsed(info, desc)) {
            const u32 slot = (desc.cbuf_offset - info.nvn_buffer_base) / 16U;
            if (seen.test(slot)) return false;
            seen.set(slot);
            continue;
        }
        if (!IsDirectNativeQmdStorageBinding(info, i)) return false;
    }
    return seen == info.nvn_buffer_used || info.nvn_buffer_dynamic;
}

template <typename Descriptors>
u32 NumDescriptors(const Descriptors& descriptors) {
    u32 num{};
    for (const auto& desc : descriptors) {
        num += desc.count;
    }
    return num;
}


/// Operations of a handle program, a stack machine over 32-bit words. Operands follow the
/// operation code in the program; values are popped right operand first.
enum class HandleOp : u32 {
    Immediate,     ///< value
    Cbuf,          ///< index, offset: the constant buffer word
    CbufDynamic,   ///< index: the word at the popped byte offset
    Storage,       ///< binding: the storage buffer word at the popped byte offset
    Add, Sub, Mul, And, Or, Xor, Shl, Shr, Sar, Neg, Not,
    UMin, UMax, SMin, SMax,
    SLt, SLe, SGt, SGe, ULt, ULe, UGt, UGe, Eq, Ne,
    LAnd, LOr, LXor, LNot,
    Select, ///< condition, true value, false value
    Tee,    ///< slot: keeps the top value in the slot (shared subexpressions)
    Load,   ///< slot: the value kept there
    Index,  ///< the element of the descriptor array being computed
};

/// How many values EvaluateHandleProgram keeps at once. The texture pass uses no program that needs
/// more, and nests its build too little to make one (see MaxHandleDepth there).
inline constexpr size_t MAX_HANDLE_PROGRAM_STACK = 1024;
/// Programs of up to this many words are evaluated on a stack of as many entries, which they can't
/// overflow: an operation takes a word at least and leaves one value more at most. Longer programs
/// are rare, and a large stack costs each evaluation (a frame over a page is probed on Windows).
inline constexpr size_t SHORT_HANDLE_PROGRAM_WORDS = 128;

/// The most values evaluating a handle program keeps at once.
[[nodiscard]] inline size_t HandleProgramStackNeed(std::span<const u32> code) {
    size_t size{};
    size_t need{};
    // As in the evaluator, an operation short of operands still leaves its result.
    const auto replace = [&size](size_t operands) { size = size - (std::min)(size, operands) + 1; };
    for (size_t pc = 0; pc < code.size();) {
        switch (static_cast<HandleOp>(code[pc++])) {
        case HandleOp::Cbuf:
            pc += 2;
            replace(0);
            break;
        case HandleOp::Immediate:
        case HandleOp::Load:
            ++pc;
            replace(0);
            break;
        case HandleOp::Index:
            replace(0);
            break;
        case HandleOp::CbufDynamic:
        case HandleOp::Storage:
            ++pc;
            replace(1);
            break;
        case HandleOp::Neg:
        case HandleOp::Not:
        case HandleOp::LNot:
            replace(1);
            break;
        case HandleOp::Tee:
            ++pc;
            break;
        case HandleOp::Select:
            replace(3);
            break;
        default: // The operations on two values
            replace(2);
            break;
        }
        need = (std::max)(need, size);
    }
    return need;
}

/// EvaluateHandleProgram on a stack of StackSize entries, checked where the code can overflow it.
template <size_t StackSize, typename ReadCbuf, typename ReadStorage>
std::optional<u32> RunHandleProgram(std::span<const u32> code, ReadCbuf& read_cbuf,
                                    ReadStorage& read_storage, u32 element) {
    std::array<u32, StackSize> stack{};
    std::array<u32, 256> slots{};
    size_t size = 0;
    const auto pop = [&]() -> u32 { return size > 0 ? stack[--size] : 0; };
    const auto push = [&](u32 value) { stack[size++] = value; };
    for (size_t pc = 0; pc < code.size();) {
        const HandleOp op = static_cast<HandleOp>(code[pc++]);
        if constexpr (StackSize > SHORT_HANDLE_PROGRAM_WORDS) {
            // The operations that take no value off the stack for the one they put on it. Going on
            // without a value would give another handle than the program's.
            if (size == stack.size() && (op == HandleOp::Immediate || op == HandleOp::Cbuf ||
                                         op == HandleOp::Load || op == HandleOp::Index)) {
                return std::nullopt;
            }
        }
        const auto operand = [&]() -> u32 { return pc < code.size() ? code[pc++] : 0; };
        if (op == HandleOp::Immediate) {
            push(operand());
            continue;
        }
        if (op == HandleOp::Cbuf) {
            const u32 index = operand();
            push(read_cbuf(index, operand()));
            continue;
        }
        if (op == HandleOp::CbufDynamic) {
            const u32 index = operand();
            push(read_cbuf(index, pop()));
            continue;
        }
        if (op == HandleOp::Storage) {
            const u32 binding = operand();
            push(read_storage(binding, pop()));
            continue;
        }
        if (op == HandleOp::Neg || op == HandleOp::Not || op == HandleOp::LNot) {
            const u32 a = pop();
            push(op == HandleOp::Neg ? 0U - a : op == HandleOp::Not ? ~a : (a == 0 ? 1U : 0U));
            continue;
        }
        if (op == HandleOp::Tee) {
            const u32 slot = operand();
            if (slot < slots.size() && size > 0) slots[slot] = stack[size - 1];
            continue;
        }
        if (op == HandleOp::Load) {
            const u32 slot = operand();
            push(slot < slots.size() ? slots[slot] : 0U);
            continue;
        }
        if (op == HandleOp::Index) {
            push(element);
            continue;
        }
        if (op == HandleOp::Select) {
            const u32 false_value = pop(), true_value = pop(), condition = pop();
            push(condition != 0 ? true_value : false_value);
            continue;
        }
        const u32 b = pop(), a = pop();
        const s32 sa = static_cast<s32>(a), sb = static_cast<s32>(b);
        switch (op) {
        case HandleOp::Add: push(a + b); break;
        case HandleOp::Sub: push(a - b); break;
        case HandleOp::Mul: push(a * b); break;
        case HandleOp::And: push(a & b); break;
        case HandleOp::Or: push(a | b); break;
        case HandleOp::Xor: push(a ^ b); break;
        case HandleOp::Shl: push(b >= 32 ? 0U : a << b); break;
        case HandleOp::Shr: push(b >= 32 ? 0U : a >> b); break;
        case HandleOp::Sar: push(static_cast<u32>(sa >> (b >= 32 ? 31 : b))); break;
        case HandleOp::UMin: push(a < b ? a : b); break;
        case HandleOp::UMax: push(a > b ? a : b); break;
        case HandleOp::SMin: push(static_cast<u32>(sa < sb ? sa : sb)); break;
        case HandleOp::SMax: push(static_cast<u32>(sa > sb ? sa : sb)); break;
        case HandleOp::SLt: push(sa < sb); break;
        case HandleOp::SLe: push(sa <= sb); break;
        case HandleOp::SGt: push(sa > sb); break;
        case HandleOp::SGe: push(sa >= sb); break;
        case HandleOp::ULt: push(a < b); break;
        case HandleOp::ULe: push(a <= b); break;
        case HandleOp::UGt: push(a > b); break;
        case HandleOp::UGe: push(a >= b); break;
        case HandleOp::Eq: push(a == b); break;
        case HandleOp::Ne: push(a != b); break;
        case HandleOp::LAnd: push(a != 0 && b != 0); break;
        case HandleOp::LOr: push(a != 0 || b != 0); break;
        case HandleOp::LXor: push((a != 0) != (b != 0)); break;
        default: return std::nullopt;
        }
    }
    if (size != 1) return std::nullopt;
    return stack[0];
}

/// Not inlined, to keep its stack out of the callers' frames.
template <typename ReadCbuf, typename ReadStorage>
YUZU_NO_INLINE std::optional<u32> RunLongHandleProgram(std::span<const u32> code,
                                                       ReadCbuf& read_cbuf,
                                                       ReadStorage& read_storage, u32 element) {
    return RunHandleProgram<MAX_HANDLE_PROGRAM_STACK>(code, read_cbuf, read_storage, element);
}

/// Runs a handle program; read_cbuf(index, offset) and read_storage(binding, offset) return the
/// words it reads, and element is the descriptor array element computed (HandleOp::Index).
/// Returns nothing for a malformed program or one needing more than MAX_HANDLE_PROGRAM_STACK.
template <typename ReadCbuf, typename ReadStorage>
std::optional<u32> EvaluateHandleProgram(std::span<const u32> code, ReadCbuf&& read_cbuf,
                                         ReadStorage&& read_storage, u32 element = 0) {
    if (code.size() > SHORT_HANDLE_PROGRAM_WORDS) {
        return RunLongHandleProgram(code, read_cbuf, read_storage, element);
    }
    return RunHandleProgram<SHORT_HANDLE_PROGRAM_WORDS>(code, read_cbuf, read_storage, element);
}

} // namespace Shader
