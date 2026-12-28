// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <stdexcept>
#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <limits>
#include <vector>

#include <boost/container/static_vector.hpp>

#include <fmt/ranges.h>

#include "common/common_types.h"
#include "common/div_ceil.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/backend/spirv/spirv_emit_context.h"
#include "shader_recompiler/frontend/ampere/native_indirect_cbuf.h"

namespace Shader::Backend::SPIRV {
namespace {
enum class Operation {
    Increment,
    Decrement,
    FPAdd,
    FPMin,
    FPMax,
};

Id ImageType(EmitContext& ctx, const TextureDescriptor& desc) {
    const spv::ImageFormat format{spv::ImageFormat::Unknown};
    const Id type{desc.is_integer ? ctx.U32[1] : ctx.F32[1]};
    const bool depth{desc.is_depth};
    const bool ms{desc.is_multisample};
    switch (desc.type) {
    case TextureType::Color1D:
        return ctx.TypeImage(type, spv::Dim::Dim1D, depth, false, false, 1, format);
    case TextureType::ColorArray1D:
        return ctx.TypeImage(type, spv::Dim::Dim1D, depth, true, false, 1, format);
    case TextureType::Color2D:
    case TextureType::Color2DRect:
        return ctx.TypeImage(type, spv::Dim::Dim2D, depth, false, ms, 1, format);
    case TextureType::ColorArray2D:
        return ctx.TypeImage(type, spv::Dim::Dim2D, depth, true, ms, 1, format);
    case TextureType::Color3D:
        return ctx.TypeImage(type, spv::Dim::Dim3D, depth, false, false, 1, format);
    case TextureType::ColorCube:
        return ctx.TypeImage(type, spv::Dim::Cube, depth, false, false, 1, format);
    case TextureType::ColorArrayCube:
        return ctx.TypeImage(type, spv::Dim::Cube, depth, true, false, 1, format);
    case TextureType::Buffer:
        break;
    }
    throw InvalidArgument("Invalid texture type {}", desc.type);
}

spv::ImageFormat GetImageFormat(ImageFormat format) {
    switch (format) {
    case ImageFormat::Typeless:
        return spv::ImageFormat::Unknown;
    case ImageFormat::R8_UINT:
        return spv::ImageFormat::R8ui;
    case ImageFormat::R8_SINT:
        return spv::ImageFormat::R8i;
    case ImageFormat::R16_UINT:
        return spv::ImageFormat::R16ui;
    case ImageFormat::R16_SINT:
        return spv::ImageFormat::R16i;
    case ImageFormat::R32_UINT:
        return spv::ImageFormat::R32ui;
    case ImageFormat::R32G32_UINT:
        return spv::ImageFormat::Rg32ui;
    case ImageFormat::R32G32B32A32_UINT:
        return spv::ImageFormat::Rgba32ui;
    }
    throw InvalidArgument("Invalid image format {}", format);
}

/// Whether declaring a storage image of this format needs StorageImageExtendedFormats: the
/// formats the SPIR-V grammar lists under that capability. Unknown and the 13 formats the Shader
/// capability covers need nothing more, and R64ui/R64i need Int64ImageEXT instead.
bool NeedsExtendedFormats(spv::ImageFormat format) {
    switch (format) {
    case spv::ImageFormat::Rg32f:
    case spv::ImageFormat::Rg16f:
    case spv::ImageFormat::R11fG11fB10f:
    case spv::ImageFormat::R16f:
    case spv::ImageFormat::Rgba16:
    case spv::ImageFormat::Rgb10A2:
    case spv::ImageFormat::Rg16:
    case spv::ImageFormat::Rg8:
    case spv::ImageFormat::R16:
    case spv::ImageFormat::R8:
    case spv::ImageFormat::Rgba16Snorm:
    case spv::ImageFormat::Rg16Snorm:
    case spv::ImageFormat::Rg8Snorm:
    case spv::ImageFormat::R16Snorm:
    case spv::ImageFormat::R8Snorm:
    case spv::ImageFormat::Rg32i:
    case spv::ImageFormat::Rg16i:
    case spv::ImageFormat::Rg8i:
    case spv::ImageFormat::R16i:
    case spv::ImageFormat::R8i:
    case spv::ImageFormat::Rgb10a2ui:
    case spv::ImageFormat::Rg32ui:
    case spv::ImageFormat::Rg16ui:
    case spv::ImageFormat::Rg8ui:
    case spv::ImageFormat::R16ui:
    case spv::ImageFormat::R8ui:
        return true;
    default:
        return false;
    }
}

bool Is1D(TextureType type) {
    return type == TextureType::Color1D || type == TextureType::ColorArray1D;
}

enum class StorageSampled { Float, Unsigned, Signed };

// The sampled type of a storage image or texel buffer, which Vulkan requires to have the numeric
// type of a declared format. A format with a signed/unsigned numeric type takes that type;
// otherwise it takes the bound view's: float, or unsigned for an integer view.
StorageSampled StorageSampledOf(ImageFormat format, bool view_is_integer) {
    switch (format) {
    case ImageFormat::Typeless:
        break;
    case ImageFormat::R8_SINT:
    case ImageFormat::R16_SINT:
        return StorageSampled::Signed;
    default:
        return StorageSampled::Unsigned;
    }
    return view_is_integer ? StorageSampled::Unsigned : StorageSampled::Float;
}

Id StorageSampledType(const EmitContext& ctx, StorageSampled sampled) {
    switch (sampled) {
    case StorageSampled::Float:
        return ctx.F32[1];
    case StorageSampled::Unsigned:
        return ctx.U32[1];
    case StorageSampled::Signed:
        return ctx.S32[1];
    }
    throw InvalidArgument("Invalid storage sampled type {}", sampled);
}

Id ImageType(EmitContext& ctx, const ImageDescriptor& desc, Id sampled_type) {
    const spv::ImageFormat format{GetImageFormat(desc.format)};
    switch (desc.type) {
    case TextureType::Color1D:
        return ctx.TypeImage(sampled_type, spv::Dim::Dim1D, false, false, false, 2, format);
    case TextureType::ColorArray1D:
        return ctx.TypeImage(sampled_type, spv::Dim::Dim1D, false, true, false, 2, format);
    case TextureType::Color2D:
        return ctx.TypeImage(sampled_type, spv::Dim::Dim2D, false, false, false, 2, format);
    case TextureType::ColorArray2D:
        return ctx.TypeImage(sampled_type, spv::Dim::Dim2D, false, true, false, 2, format);
    case TextureType::Color3D:
        return ctx.TypeImage(sampled_type, spv::Dim::Dim3D, false, false, false, 2, format);
    case TextureType::Buffer:
        throw NotImplementedException("Image buffer");
    default:
        break;
    }
    throw InvalidArgument("Invalid texture type {}", desc.type);
}

Id DefineVariable(EmitContext& ctx, Id type, std::optional<spv::BuiltIn> builtin,
                  spv::StorageClass storage_class, std::optional<Id> initializer = std::nullopt) {
    const Id pointer_type{ctx.TypePointer(storage_class, type)};
    const Id id{ctx.AddGlobalVariable(pointer_type, storage_class, initializer)};
    if (builtin) {
        ctx.Decorate(id, spv::Decoration::BuiltIn, *builtin);
    }
    ctx.interfaces.push_back(id);
    return id;
}

u32 NumVertices(InputTopology input_topology) {
    switch (input_topology) {
    case InputTopology::Points:
        return 1;
    case InputTopology::Lines:
        return 2;
    case InputTopology::LinesAdjacency:
        return 4;
    case InputTopology::Triangles:
        return 3;
    case InputTopology::TrianglesAdjacency:
        return 6;
    }
    throw InvalidArgument("Invalid input topology {}", input_topology);
}

Id DefineInput(EmitContext& ctx, Id type, bool per_invocation,
               std::optional<spv::BuiltIn> builtin = std::nullopt) {
    switch (ctx.stage) {
    case Stage::TessellationControl:
    case Stage::TessellationEval:
        if (per_invocation) {
            type = ctx.TypeArray(type, ctx.Const(32u));
        }
        break;
    case Stage::Geometry:
        if (per_invocation) {
            const u32 num_vertices{NumVertices(ctx.runtime_info.input_topology)};
            type = ctx.TypeArray(type, ctx.Const(num_vertices));
        }
        break;
    default:
        break;
    }
    return DefineVariable(ctx, type, builtin, spv::StorageClass::Input);
}

Id DefineOutput(EmitContext& ctx, Id type, std::optional<u32> invocations,
                std::optional<spv::BuiltIn> builtin = std::nullopt,
                std::optional<Id> initializer = std::nullopt) {
    if (invocations && ctx.stage == Stage::TessellationControl) {
        type = ctx.TypeArray(type, ctx.Const(*invocations));
        if (initializer) {
            // One copy of the initializer for each output vertex
            const std::vector<Id> copies(*invocations, *initializer);
            initializer = ctx.ConstantComposite(type, copies);
        }
    }
    return DefineVariable(ctx, type, builtin, spv::StorageClass::Output, initializer);
}

void DefineGenericOutput(EmitContext& ctx, size_t index, std::optional<u32> invocations) {
    static constexpr std::string_view swizzle{"xyzw"};
    // Reflected stream metadata must fit the actual fixed backing table.
    // A corrupt count may otherwise index past xfb_varyings even before
    // any SPIR-V instruction is emitted.
    if (ctx.runtime_info.xfb_count > ctx.runtime_info.xfb_varyings.size()) {
        throw NotImplementedException("Transform-feedback varying count exceeds backing");
    }
    const size_t base_attr_index{static_cast<size_t>(IR::Attribute::Generic0X) + index * 4};
    u32 element{0};
    while (element < 4) {
        const u32 remainder{4 - element};
        const TransformFeedbackVarying* xfb_varying{};
        const size_t xfb_varying_index{base_attr_index + element};
        if (xfb_varying_index < ctx.runtime_info.xfb_count) {
            xfb_varying = &ctx.runtime_info.xfb_varyings[xfb_varying_index];
            xfb_varying = xfb_varying->components > 0 ? xfb_varying : nullptr;
        }
        const u32 num_components{xfb_varying ? xfb_varying->components : remainder};
        // Invalid partitions used to index F32[] and fill output_generics
        // beyond four components. Reject before declaring an output or
        // decorating any stream variable; never silently truncate writes.
        if (num_components == 0 || num_components > remainder) {
            throw NotImplementedException("Invalid transform-feedback component partition");
        }
        // Xfb Offset is a byte offset into each vertex's interleaved
        // stride. Validate the complete component range before emitting
        // decorations that would write past this guest stream record.
        if (xfb_varying &&
            ((xfb_varying->offset & 3U) != 0 ||
             (xfb_varying->stride & 3U) != 0 ||
             xfb_varying->offset > xfb_varying->stride ||
             num_components > (xfb_varying->stride - xfb_varying->offset) / 4U)) {
            throw NotImplementedException("Invalid transform-feedback byte stride/offset");
        }

        const Id id{DefineOutput(ctx, ctx.F32[num_components], invocations)};
        ctx.Decorate(id, spv::Decoration::Location, static_cast<u32>(index));
        if (element > 0) {
            ctx.Decorate(id, spv::Decoration::Component, element);
        }
        if (xfb_varying) {
            ctx.Decorate(id, spv::Decoration::XfbBuffer, xfb_varying->buffer);
            ctx.Decorate(id, spv::Decoration::XfbStride, xfb_varying->stride);
            ctx.Decorate(id, spv::Decoration::Offset, xfb_varying->offset);
            if (ctx.stage == Stage::Geometry && xfb_varying->stream != 0) {
                ctx.Decorate(id, spv::Decoration::Stream, xfb_varying->stream);
            }
        }
        if (num_components < 4 || element > 0) {
            const std::string_view subswizzle{swizzle.substr(element, num_components)};
            ctx.Name(id, fmt::format("out_attr{}_{}", index, subswizzle));
        } else {
            ctx.Name(id, fmt::format("out_attr{}", index));
        }
        const GenericElementInfo info{
            .id = id,
            .first_element = element,
            .num_components = num_components,
        };
        std::fill_n(ctx.output_generics[index].begin() + element, num_components, info);
        element += num_components;
    }
}

Id GetAttributeType(EmitContext& ctx, AttributeType type) {
    switch (type) {
    case AttributeType::Float:
        return ctx.F32[4];
    case AttributeType::SignedInt:
        return ctx.TypeVector(ctx.TypeInt(32, true), 4);
    case AttributeType::UnsignedInt:
        return ctx.U32[4];
    case AttributeType::SignedScaled:
        return ctx.profile.support_scaled_attributes ? ctx.F32[4]
                                                     : ctx.TypeVector(ctx.TypeInt(32, true), 4);
    case AttributeType::UnsignedScaled:
        return ctx.profile.support_scaled_attributes ? ctx.F32[4] : ctx.U32[4];
    case AttributeType::Disabled:
        break;
    }
    throw InvalidArgument("Invalid attribute type {}", type);
}

InputGenericInfo GetAttributeInfo(EmitContext& ctx, AttributeType type, Id id) {
    switch (type) {
    case AttributeType::Float:
        return InputGenericInfo{id, ctx.input_f32, ctx.F32[1], InputGenericLoadOp::None};
    case AttributeType::UnsignedInt:
        return InputGenericInfo{id, ctx.input_u32, ctx.U32[1], InputGenericLoadOp::Bitcast};
    case AttributeType::SignedInt:
        return InputGenericInfo{id, ctx.input_s32, ctx.TypeInt(32, true),
                                InputGenericLoadOp::Bitcast};
    case AttributeType::SignedScaled:
        return ctx.profile.support_scaled_attributes
                   ? InputGenericInfo{id, ctx.input_f32, ctx.F32[1], InputGenericLoadOp::None}
                   : InputGenericInfo{id, ctx.input_s32, ctx.TypeInt(32, true),
                                      InputGenericLoadOp::SToF};
    case AttributeType::UnsignedScaled:
        return ctx.profile.support_scaled_attributes
                   ? InputGenericInfo{id, ctx.input_f32, ctx.F32[1], InputGenericLoadOp::None}
                   : InputGenericInfo{id, ctx.input_u32, ctx.U32[1], InputGenericLoadOp::UToF};
    case AttributeType::Disabled:
        return InputGenericInfo{};
    }
    throw InvalidArgument("Invalid attribute type {}", type);
}

std::string_view StageName(Stage stage) {
    switch (stage) {
    case Stage::VertexA:
        return "vs_a";
    case Stage::VertexB:
        return "vs";
    case Stage::TessellationControl:
        return "tcs";
    case Stage::TessellationEval:
        return "tes";
    case Stage::Geometry:
        return "gs";
    case Stage::Fragment:
        return "fs";
    case Stage::Compute:
        return "cs";
    case Stage::Task:
        return "ts";
    case Stage::Mesh:
        return "ms";
    }
    throw InvalidArgument("Invalid stage {}", stage);
}

template <typename... Args>
void Name(EmitContext& ctx, Id object, std::string_view format_str, Args&&... args) {
    ctx.Name(object, fmt::format(fmt::runtime(format_str), StageName(ctx.stage),
                                 std::forward<Args>(args)...)
                         .c_str());
}

void DefineConstBuffers(EmitContext& ctx, const Info& info, Id UniformDefinitions::*member_type,
                        u32 binding, Id type, char type_char, u32 element_size) {
    const Id array_type{ctx.TypeLaidOutArray(type, 65536U / element_size, element_size)};

    const Id struct_type{ctx.TypeStruct(array_type)};
    Name(ctx, struct_type, "{}_cbuf_block_{}{}", ctx.stage, type_char, element_size * CHAR_BIT);
    ctx.Decorate(struct_type, spv::Decoration::Block);
    ctx.MemberName(struct_type, 0, "data");
    ctx.MemberDecorate(struct_type, 0, spv::Decoration::Offset, 0U);

    const Id struct_pointer_type{ctx.TypePointer(spv::StorageClass::Uniform, struct_type)};
    const Id uniform_type{ctx.TypePointer(spv::StorageClass::Uniform, type)};
    ctx.uniform_types.*member_type = uniform_type;

    for (const ConstantBufferDescriptor& desc : info.constant_buffer_descriptors) {
        const Id id{ctx.AddGlobalVariable(struct_pointer_type, spv::StorageClass::Uniform)};
        ctx.Decorate(id, spv::Decoration::Binding, binding);
        ctx.Decorate(id, spv::Decoration::DescriptorSet, 0U);
        ctx.Name(id, fmt::format("c{}", desc.index));
        for (size_t i = 0; i < desc.count; ++i) {
            ctx.cbufs[desc.index + i].*member_type = id;
        }
        if (ctx.profile.supported_spirv >= 0x00010400) {
            ctx.interfaces.push_back(id);
        }
        binding += desc.count;
    }
}

void DefineSsbos(EmitContext& ctx, StorageTypeDefinition& type_def,
                 Id StorageDefinitions::*member_type, const Info& info, u32 binding, Id type,
                 u32 stride) {
    const Id array_type{ctx.TypeRuntimeArray(type)};
    ctx.Decorate(array_type, spv::Decoration::ArrayStride, stride);

    const Id struct_type{ctx.TypeStruct(array_type)};
    ctx.Decorate(struct_type, spv::Decoration::Block);
    ctx.MemberDecorate(struct_type, 0, spv::Decoration::Offset, 0U);
    if (info.requires_coherent_global_memory) {
        ctx.MemberDecorate(struct_type, 0, spv::Decoration::Coherent);
    }

    const Id struct_pointer{ctx.TypePointer(spv::StorageClass::StorageBuffer, struct_type)};
    type_def.array = struct_pointer;
    type_def.element = ctx.TypePointer(spv::StorageClass::StorageBuffer, type);

    u32 index{};
    for (const StorageBufferDescriptor& desc : info.storage_buffers_descriptors) {
        if (desc.count == 0 || desc.count > ctx.ssbos.size() - index) {
            throw NotImplementedException("Flattened SSBO layout exceeds reflection capacity");
        }
        // Each statically indexed element has its own buffer and descriptor
        // binding. Keep the same flattened order as the Vulkan layout and
        // the BufferCache/QMD resource walker; never alias an array to slot 0.
        for (u32 element = 0; element < desc.count; ++element) {
            const Id id{ctx.AddGlobalVariable(struct_pointer, spv::StorageClass::StorageBuffer)};
            ctx.Decorate(id, spv::Decoration::Binding, binding++);
            ctx.Decorate(id, spv::Decoration::DescriptorSet, 0U);
            ctx.Name(id, fmt::format("ssbo{}", index));
            if (ctx.profile.supported_spirv >= 0x00010400) {
                ctx.interfaces.push_back(id);
            }
            ctx.ssbos[index++].*member_type = id;
        }
    }
}

Id CasFunction(EmitContext& ctx, Operation operation, Id value_type) {
    const Id func_type{ctx.TypeFunction(value_type, value_type, value_type)};
    const Id func{ctx.OpFunction(value_type, spv::FunctionControlMask::MaskNone, func_type)};
    const Id op_a{ctx.OpFunctionParameter(value_type)};
    const Id op_b{ctx.OpFunctionParameter(value_type)};
    ctx.AddLabel();
    Id result{};
    switch (operation) {
    case Operation::Increment: {
        const Id pred{ctx.OpUGreaterThanEqual(ctx.U1, op_a, op_b)};
        const Id incr{ctx.OpIAdd(value_type, op_a, ctx.Constant(value_type, 1))};
        result = ctx.OpSelect(value_type, pred, ctx.u32_zero_value, incr);
        break;
    }
    case Operation::Decrement: {
        const Id lhs{ctx.OpIEqual(ctx.U1, op_a, ctx.Constant(value_type, 0u))};
        const Id rhs{ctx.OpUGreaterThan(ctx.U1, op_a, op_b)};
        const Id pred{ctx.OpLogicalOr(ctx.U1, lhs, rhs)};
        const Id decr{ctx.OpISub(value_type, op_a, ctx.Constant(value_type, 1))};
        result = ctx.OpSelect(value_type, pred, op_b, decr);
        break;
    }
    case Operation::FPAdd:
        result = ctx.OpFAdd(value_type, op_a, op_b);
        break;
    case Operation::FPMin:
        result = ctx.OpFMin(value_type, op_a, op_b);
        break;
    case Operation::FPMax:
        result = ctx.OpFMax(value_type, op_a, op_b);
        break;
    default:
        break;
    }
    ctx.OpReturnValue(result);
    ctx.OpFunctionEnd();
    return func;
}

Id CasLoop(EmitContext& ctx, Operation operation, Id array_pointer, Id element_pointer,
           Id value_type, Id memory_type, spv::Scope scope) {
    const bool is_shared{scope == spv::Scope::Workgroup};
    const bool is_struct{!is_shared || ctx.uses_explicit_workgroup_layout};
    const Id cas_func{CasFunction(ctx, operation, value_type)};
    const Id zero{ctx.u32_zero_value};
    const Id scope_id{ctx.Const(static_cast<u32>(scope))};

    const Id loop_header{ctx.OpLabel()};
    const Id continue_block{ctx.OpLabel()};
    const Id merge_block{ctx.OpLabel()};
    const Id func_type{is_shared
                           ? ctx.TypeFunction(value_type, ctx.U32[1], value_type)
                           : ctx.TypeFunction(value_type, ctx.U32[1], value_type, array_pointer)};

    const Id func{ctx.OpFunction(value_type, spv::FunctionControlMask::MaskNone, func_type)};
    const Id index{ctx.OpFunctionParameter(ctx.U32[1])};
    const Id op_b{ctx.OpFunctionParameter(value_type)};
    const Id base{is_shared ? ctx.shared_memory_u32 : ctx.OpFunctionParameter(array_pointer)};
    ctx.AddLabel();
    // A failed compare-exchange returns the value that actually won. Keep that value as the
    // next expected word instead of issuing a plain reload that may remain stale on AMD/RADV.
    const Id expected_var{ctx.AddLocalVariable(
        ctx.TypePointer(spv::StorageClass::Function, ctx.U32[1]), spv::StorageClass::Function)};
    const Id word_pointer{is_struct ? ctx.OpAccessChain(element_pointer, base, zero, index)
                                    : ctx.OpAccessChain(element_pointer, base, index)};
    ctx.OpStore(expected_var, ctx.OpLoad(ctx.U32[1], word_pointer));
    ctx.OpBranch(loop_header);
    ctx.AddLabel(loop_header);

    ctx.OpLoopMerge(merge_block, continue_block, spv::LoopControlMask::MaskNone);
    ctx.OpBranch(continue_block);

    ctx.AddLabel(continue_block);
    if (value_type.value == ctx.F32[2].value) {
        const Id u32_value{ctx.OpLoad(ctx.U32[1], expected_var)};
        const Id value{ctx.OpUnpackHalf2x16(ctx.F32[2], u32_value)};
        const Id new_value{ctx.OpFunctionCall(value_type, cas_func, value, op_b)};
        const Id u32_new_value{ctx.OpPackHalf2x16(ctx.U32[1], new_value)};
        const Id atomic_res{ctx.OpAtomicCompareExchange(ctx.U32[1], word_pointer, scope_id, zero,
                                                        zero, u32_new_value, u32_value)};
        ctx.OpStore(expected_var, atomic_res);
        const Id success{ctx.OpIEqual(ctx.U1, atomic_res, u32_value)};
        ctx.OpBranchConditional(success, merge_block, loop_header);

        ctx.AddLabel(merge_block);
        ctx.OpReturnValue(ctx.OpUnpackHalf2x16(ctx.F32[2], atomic_res));
    } else {
        const Id value{ctx.OpLoad(memory_type, expected_var)};
        const bool matching_type{value_type.value == memory_type.value};
        const Id bitcast_value{matching_type ? value : ctx.OpBitcast(value_type, value)};
        const Id cal_res{ctx.OpFunctionCall(value_type, cas_func, bitcast_value, op_b)};
        const Id new_value{matching_type ? cal_res : ctx.OpBitcast(memory_type, cal_res)};
        const Id atomic_res{ctx.OpAtomicCompareExchange(ctx.U32[1], word_pointer, scope_id, zero,
                                                        zero, new_value, value)};
        ctx.OpStore(expected_var, atomic_res);
        const Id success{ctx.OpIEqual(ctx.U1, atomic_res, value)};
        ctx.OpBranchConditional(success, merge_block, loop_header);

        ctx.AddLabel(merge_block);
        ctx.OpReturnValue(ctx.OpBitcast(value_type, atomic_res));
    }
    ctx.OpFunctionEnd();
    return func;
}

// An atomic float add has no SPIR-V instruction, so it is a compare-exchange loop (CasLoop). GPUs
// usually run the invocations of one subgroup in step, so they all read the same word and only
// one exchange a round succeeds: a work group whose every invocation adds to the same words
// (Ocarina of Time 1.0.0 sums its sky's spherical harmonics that way, 1,024 invocations into 12
// words) then takes about as many rounds per subgroup as it has lanes. Here the subgroup's active
// invocations that all add to one word add their values up, and the first of them writes the sum:
// one exchange a subgroup, which is also what that game's later version does in its own shader.
// Invocations adding to different words each run the loop as before.
// What differs from the loop per invocation: the order of the adds, which was never defined (a
// sum of only -0 values adds +0); the return value, zero and not the word's old value, so this is
// only for an add nobody reads; and an invocation other than the first returns before its value
// is in the word.
Id SubgroupF32Add(EmitContext& ctx, Id cas_loop, Id array_pointer) {
    const Id func_type{ctx.TypeFunction(ctx.F32[1], ctx.U32[1], ctx.F32[1], array_pointer)};
    const Id func{ctx.OpFunction(ctx.F32[1], spv::FunctionControlMask::MaskNone, func_type)};
    const Id index{ctx.OpFunctionParameter(ctx.U32[1])};
    const Id value{ctx.OpFunctionParameter(ctx.F32[1])};
    const Id base{ctx.OpFunctionParameter(array_pointer)};
    const Id write_block{ctx.OpLabel()};
    const Id merge_block{ctx.OpLabel()};
    ctx.AddLabel();
    const Id scope{ctx.Const(static_cast<u32>(spv::Scope::Subgroup))};
    const Id same_word{ctx.OpGroupNonUniformAllEqual(ctx.U1, scope, index)};
    // Sirit has no OpGroupNonUniformFAdd: a shuffle of the same shape, renamed by RewriteOpcodes.
    const Id sum{ctx.OpGroupNonUniformShuffleXor(ctx.F32[1], scope, value, value)};
    ctx.opcode_rewrites.emplace_back(sum.value, spv::Op::OpGroupNonUniformFAdd);
    const Id active{ctx.OpGroupNonUniformBallot(ctx.U32[4], scope, ctx.true_value)};
    const Id first{ctx.OpGroupNonUniformBallotFindLSB(ctx.U32[1], scope, active)};
    const Id lane{ctx.OpLoad(ctx.U32[1], ctx.subgroup_local_invocation_id)};
    const Id is_first{ctx.OpIEqual(ctx.U1, lane, first)};
    const Id addend{ctx.OpSelect(ctx.F32[1], same_word, sum, value)};
    const Id writes{ctx.OpLogicalOr(ctx.U1, ctx.OpLogicalNot(ctx.U1, same_word), is_first)};
    ctx.OpSelectionMerge(merge_block, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(writes, write_block, merge_block);
    ctx.AddLabel(write_block);
    ctx.OpFunctionCall(ctx.F32[1], cas_loop, index, addend, base);
    ctx.OpBranch(merge_block);
    ctx.AddLabel(merge_block);
    ctx.OpReturnValue(ctx.f32_zero_value);
    ctx.OpFunctionEnd();
    return func;
}

template <typename Desc>
std::string NameOf(Stage stage, const Desc& desc, std::string_view prefix) {
    if (desc.count > 1) {
        return fmt::format("{}_{}{}_{:02x}x{}", StageName(stage), prefix, desc.cbuf_index,
                           desc.cbuf_offset, desc.count);
    } else {
        return fmt::format("{}_{}{}_{:02x}", StageName(stage), prefix, desc.cbuf_index,
                           desc.cbuf_offset);
    }
}

Id DescType(EmitContext& ctx, Id sampled_type, Id pointer_type, u32 count) {
    if (count > 1) {
        const Id array_type{ctx.TypeArray(sampled_type, ctx.Const(count))};
        return ctx.TypePointer(spv::StorageClass::UniformConstant, array_type);
    } else {
        return pointer_type;
    }
}
} // Anonymous namespace

void VectorTypes::Define(Sirit::Module& sirit_ctx, Id base_type, std::string_view name) {
    defs[0] = sirit_ctx.Name(base_type, name);

    std::array<char, 6> def_name;
    for (int i = 1; i < 4; ++i) {
        const std::string_view def_name_view(
            def_name.data(),
            fmt::format_to_n(def_name.data(), def_name.size(), "{}x{}", name, i + 1).size);
        defs[static_cast<size_t>(i)] =
            sirit_ctx.Name(sirit_ctx.TypeVector(base_type, i + 1), def_name_view);
    }
}

EmitContext::EmitContext(const Profile& profile_, const RuntimeInfo& runtime_info_,
                         IR::Program& program, Bindings& bindings)
    : Sirit::Module(profile_.supported_spirv), profile{profile_}, runtime_info{runtime_info_},
      stage{program.stage},
      requires_coherent_global_memory{program.info.requires_coherent_global_memory},
      texture_rescaling_index{bindings.texture_scaling_index},
      image_rescaling_index{bindings.image_scaling_index} {
    const bool is_unified{profile.unified_descriptor_binding};
    u32& uniform_binding{is_unified ? bindings.unified : bindings.uniform_buffer};
    u32& storage_binding{is_unified ? bindings.unified : bindings.storage_buffer};
    u32& texture_binding{is_unified ? bindings.unified : bindings.texture};
    u32& image_binding{is_unified ? bindings.unified : bindings.image};
    AddCapability(spv::Capability::Shader);
    DefineCommonTypes(program.info);
    DefineCommonConstants();
    DefineInterfaces(program);
    DefineMesh(program);
    DefineLocalMemory(program);
    DefineSharedMemory(program);
    DefineSharedMemoryFunctions(program);
    DefineConstantBuffers(program.info, uniform_binding);
    DefineConstantBufferIndirectFunctions(program.info);
    has_unread_storage_f32_add = std::ranges::any_of(program.blocks, [](const IR::Block* block) {
        return std::ranges::any_of(block->Instructions(), [](const IR::Inst& inst) {
            return inst.GetOpcode() == IR::Opcode::StorageAtomicAddF32 && !inst.HasUses();
        });
    });
    DefineStorageBuffers(program.info, storage_binding);
    DefineTextureBuffers(program.info, texture_binding);
    requires_coherent_image_memory = std::any_of(
        program.info.image_descriptors.begin(), program.info.image_descriptors.end(),
        [](const auto& desc) { return desc.is_byte_addressed; });
    DefineImageBuffers(program.info, image_binding);
    DefineTextures(program.info, texture_binding, bindings.texture_scaling_index);
    DefineImages(program.info, image_binding, bindings.image_scaling_index);
    DefineAttributeMemAccess(program.info);
    DefineWriteStorageCasLoopFunction(program.info);
    DefineGlobalMemoryFunctions(program);
    DefineRescalingInput(program.info);
    DefineRenderArea(program.info);
}

EmitContext::~EmitContext() = default;

Id EmitContext::Def(const IR::Value& value) {
    if (!value.IsImmediate()) {
        return value.InstRecursive()->Definition<Id>();
    }
    switch (value.Type()) {
    case IR::Type::Void:
        // Void instructions are used for optional arguments (e.g. texture offsets)
        // They are not meant to be used in the SPIR-V module
        return Id{};
    case IR::Type::U1:
        return value.U1() ? true_value : false_value;
    case IR::Type::U32:
        return Const(value.U32());
    case IR::Type::U64:
        return Constant(U64, value.U64());
    case IR::Type::F32:
        return Const(value.F32());
    case IR::Type::F64:
        return Constant(F64[1], value.F64());
    default:
        throw NotImplementedException("Immediate type {}", value.Type());
    }
}

Id EmitContext::BitOffset8(const IR::Value& offset) {
    if (offset.IsImmediate()) {
        return Const((offset.U32() % 4) * 8);
    }
    return OpBitwiseAnd(U32[1], OpShiftLeftLogical(U32[1], Def(offset), Const(3u)), Const(24u));
}

Id EmitContext::BitOffset16(const IR::Value& offset) {
    if (offset.IsImmediate()) {
        return Const(((offset.U32() / 2) % 2) * 16);
    }
    return OpBitwiseAnd(U32[1], OpShiftLeftLogical(U32[1], Def(offset), Const(3u)), Const(16u));
}

void EmitContext::DefineCommonTypes(const Info& info) {
    void_id = TypeVoid();

    U1 = Name(TypeBool(), "u1");

    F32.Define(*this, TypeFloat(32), "f32");
    U32.Define(*this, TypeInt(32, false), "u32");
    S32.Define(*this, TypeInt(32, true), "s32");

    private_u32 = Name(TypePointer(spv::StorageClass::Private, U32[1]), "private_u32");

    input_f32 = Name(TypePointer(spv::StorageClass::Input, F32[1]), "input_f32");
    input_u32 = Name(TypePointer(spv::StorageClass::Input, U32[1]), "input_u32");
    input_s32 = Name(TypePointer(spv::StorageClass::Input, TypeInt(32, true)), "input_s32");

    output_f32 = Name(TypePointer(spv::StorageClass::Output, F32[1]), "output_f32");
    output_u32 = Name(TypePointer(spv::StorageClass::Output, U32[1]), "output_u32");

    if (info.uses_int8 && profile.support_int8) {
        AddCapability(spv::Capability::Int8);
        U8 = Name(TypeInt(8, false), "u8");
        S8 = Name(TypeInt(8, true), "s8");
    }
    if (info.uses_int16 && profile.support_int16) {
        AddCapability(spv::Capability::Int16);
        U16 = Name(TypeInt(16, false), "u16");
        S16 = Name(TypeInt(16, true), "s16");
    }
    if (info.uses_int64 && profile.support_int64) {
        AddCapability(spv::Capability::Int64);
        U64 = Name(TypeInt(64, false), "u64");
    }
    if (info.uses_fp16) {
        AddCapability(spv::Capability::Float16);
        F16.Define(*this, TypeFloat(16), "f16");
    }
    if (info.uses_fp64) {
        AddCapability(spv::Capability::Float64);
        F64.Define(*this, TypeFloat(64), "f64");
    }
}

void EmitContext::DefineCommonConstants() {
    true_value = ConstantTrue(U1);
    false_value = ConstantFalse(U1);
    u32_zero_value = Const(0U);
    f32_zero_value = Const(0.0f);
}

void EmitContext::DefineInterfaces(const IR::Program& program) {
    DefineInputs(program);
    DefineOutputs(program);
}

Id EmitContext::TypeLaidOutArray(Id element_type, u32 length, u32 stride) {
    if (length > static_cast<u32>(std::numeric_limits<s32>::max())) {
        throw LogicError("Laid out array of {} elements", length);
    }
    const Id type{TypeArray(element_type, SConst(static_cast<s32>(length)))};
    const auto [declared, inserted]{laid_out_arrays.try_emplace(type.value, stride)};
    if (inserted) {
        Decorate(type, spv::Decoration::ArrayStride, stride);
    } else if (declared->second != stride) {
        throw LogicError("Array of {} elements laid out with strides {} and {}", length,
                         declared->second, stride);
    }
    return type;
}

void EmitContext::DefineLocalMemory(const IR::Program& program) {
    if (program.local_memory_size == 0) {
        return;
    }
    const u32 num_elements{Common::DivCeil(program.local_memory_size, 4U)};
    const Id element_type{TypeStruct(U32[1])};
    const Id type{TypeArray(element_type, Const(num_elements))};
    const Id pointer{TypePointer(spv::StorageClass::Private, type)};
    local_memory = AddGlobalVariable(pointer, spv::StorageClass::Private);
    if (profile.supported_spirv >= 0x00010400) {
        interfaces.push_back(local_memory);
    }
}

void EmitContext::DefineSharedMemory(const IR::Program& program) {
    // With WorkgroupMemoryExplicitLayoutKHR, either every Workgroup variable is a Block or none is.
    // Mesh programs keep their output regions in plain Workgroup arrays (DefineMesh), so their
    // shared memory must stay without layout as well.
    const bool plain_workgroup_variables{stage == Stage::Mesh};
    uses_explicit_workgroup_layout =
        profile.supported_spirv >= 0x00010400 && profile.support_explicit_workgroup_layout &&
        !plain_workgroup_variables &&
        (!program.info.uses_int8 || profile.support_workgroup_layout_8bit_access) &&
        (!program.info.uses_int16 || profile.support_workgroup_layout_16bit_access);
    if (program.shared_memory_size == 0) {
        return;
    }
    const auto make{[&](Id element_type, u32 element_size) {
        const u32 num_elements{Common::DivCeil(program.shared_memory_size, element_size)};
        const Id array_type{TypeLaidOutArray(element_type, num_elements, element_size)};

        const Id struct_type{TypeStruct(array_type)};
        MemberDecorate(struct_type, 0U, spv::Decoration::Offset, 0U);
        Decorate(struct_type, spv::Decoration::Block);

        const Id pointer{TypePointer(spv::StorageClass::Workgroup, struct_type)};
        const Id element_pointer{TypePointer(spv::StorageClass::Workgroup, element_type)};
        const Id variable{AddGlobalVariable(pointer, spv::StorageClass::Workgroup)};
        Decorate(variable, spv::Decoration::Aliased);
        interfaces.push_back(variable);

        return std::make_tuple(variable, element_pointer, pointer);
    }};
    if (uses_explicit_workgroup_layout) {
        AddExtension("SPV_KHR_workgroup_memory_explicit_layout");
        AddCapability(spv::Capability::WorkgroupMemoryExplicitLayoutKHR);
        if (program.info.uses_int8 && profile.support_int8) {
            AddCapability(spv::Capability::WorkgroupMemoryExplicitLayout8BitAccessKHR);
            std::tie(shared_memory_u8, shared_u8, std::ignore) = make(U8, 1);
        }
        if (program.info.uses_int16 && profile.support_int16) {
            AddCapability(spv::Capability::WorkgroupMemoryExplicitLayout16BitAccessKHR);
            std::tie(shared_memory_u16, shared_u16, std::ignore) = make(U16, 2);
        }
        if (program.info.uses_int64 && profile.support_int64) {
            std::tie(shared_memory_u64, shared_u64, std::ignore) = make(U64, 8);
        }
        std::tie(shared_memory_u32, shared_u32, shared_memory_u32_type) = make(U32[1], 4);
        std::tie(shared_memory_u32x2, shared_u32x2, std::ignore) = make(U32[2], 8);
        std::tie(shared_memory_u32x4, shared_u32x4, std::ignore) = make(U32[4], 16);
        return;
    }
    const u32 num_elements{Common::DivCeil(program.shared_memory_size, 4U)};
    const Id type{TypeArray(U32[1], Const(num_elements))};
    shared_memory_u32_type = TypePointer(spv::StorageClass::Workgroup, type);

    shared_u32 = TypePointer(spv::StorageClass::Workgroup, U32[1]);
    shared_memory_u32 = AddGlobalVariable(shared_memory_u32_type, spv::StorageClass::Workgroup);
    interfaces.push_back(shared_memory_u32);

    const Id func_type{TypeFunction(void_id, U32[1], U32[1])};
    const auto make_function{[&](u32 mask, u32 size) {
        const Id loop_header{OpLabel()};
        const Id continue_block{OpLabel()};
        const Id merge_block{OpLabel()};

        const Id func{OpFunction(void_id, spv::FunctionControlMask::MaskNone, func_type)};
        const Id offset{OpFunctionParameter(U32[1])};
        const Id insert_value{OpFunctionParameter(U32[1])};
        AddLabel();
        const Id expected_var{AddLocalVariable(TypePointer(spv::StorageClass::Function, U32[1]),
                                               spv::StorageClass::Function)};
        const Id word_offset{OpShiftRightArithmetic(U32[1], offset, Const(2U))};
        const Id shift_offset{OpShiftLeftLogical(U32[1], offset, Const(3U))};
        const Id bit_offset{OpBitwiseAnd(U32[1], shift_offset, Const(mask))};
        const Id count{Const(size)};
        const Id word_pointer{OpAccessChain(shared_u32, shared_memory_u32, word_offset)};
        OpStore(expected_var, OpLoad(U32[1], word_pointer));
        OpBranch(loop_header);

        AddLabel(loop_header);
        OpLoopMerge(merge_block, continue_block, spv::LoopControlMask::MaskNone);
        OpBranch(continue_block);

        AddLabel(continue_block);
        const Id old_value{OpLoad(U32[1], expected_var)};
        const Id new_value{OpBitFieldInsert(U32[1], old_value, insert_value, bit_offset, count)};
        const Id atomic_res{OpAtomicCompareExchange(U32[1], word_pointer, Const(1U), u32_zero_value,
                                                    u32_zero_value, new_value, old_value)};
        OpStore(expected_var, atomic_res);
        const Id success{OpIEqual(U1, atomic_res, old_value)};
        OpBranchConditional(success, merge_block, loop_header);

        AddLabel(merge_block);
        OpReturn();
        OpFunctionEnd();
        return func;
    }};
    if (program.info.uses_int8) {
        shared_store_u8_func = make_function(24, 8);
    }
    if (program.info.uses_int16) {
        shared_store_u16_func = make_function(16, 16);
    }
}

void EmitContext::DefineSharedMemoryFunctions(const IR::Program& program) {
    if (program.info.uses_shared_increment) {
        increment_cas_shared = CasLoop(*this, Operation::Increment, shared_memory_u32_type,
                                       shared_u32, U32[1], U32[1], spv::Scope::Workgroup);
    }
    if (program.info.uses_shared_decrement) {
        decrement_cas_shared = CasLoop(*this, Operation::Decrement, shared_memory_u32_type,
                                       shared_u32, U32[1], U32[1], spv::Scope::Workgroup);
    }
}

void EmitContext::DefineAttributeMemAccess(const Info& info) {
    const auto make_load{[&] {
        // Indexed fetch uses an explicit vertex coordinate in TCS/TES and
        // Geometry. Keep the function signature identical to the IR caller.
        const bool is_array{stage == Stage::Geometry ||
                            stage == Stage::TessellationControl ||
                            stage == Stage::TessellationEval};
        const Id end_block{OpLabel()};
        const Id default_label{OpLabel()};

        const Id func_type_load{is_array ? TypeFunction(F32[1], U32[1], U32[1])
                                         : TypeFunction(F32[1], U32[1])};
        const Id func{OpFunction(F32[1], spv::FunctionControlMask::MaskNone, func_type_load)};
        const Id offset{OpFunctionParameter(U32[1])};
        const Id vertex{is_array ? OpFunctionParameter(U32[1]) : Id{}};

        AddLabel();
        const Id base_index{OpShiftRightArithmetic(U32[1], offset, Const(2U))};
        const Id masked_index{OpBitwiseAnd(U32[1], base_index, Const(3U))};
        const Id compare_index{OpShiftRightArithmetic(U32[1], base_index, Const(2U))};
        std::vector<Sirit::Literal> literals;
        std::vector<Id> labels;
        if (info.loads.AnyComponent(IR::Attribute::PositionX)) {
            literals.push_back(static_cast<u32>(IR::Attribute::PositionX) >> 2);
            labels.push_back(OpLabel());
        }
        const u32 base_attribute_value = static_cast<u32>(IR::Attribute::Generic0X) >> 2;
        for (u32 index = 0; index < static_cast<u32>(IR::NUM_GENERICS); ++index) {
            if (!info.loads.Generic(index)) {
                continue;
            }
            literals.push_back(base_attribute_value + index);
            labels.push_back(OpLabel());
        }
        OpSelectionMerge(end_block, spv::SelectionControlMask::MaskNone);
        OpSwitch(compare_index, default_label, literals, labels);
        AddLabel(default_label);
        OpReturnValue(Const(0.0f));
        size_t label_index{0};
        if (info.loads.AnyComponent(IR::Attribute::PositionX)) {
            AddLabel(labels[label_index]);
            const Id pointer{[&]() {
                if (need_input_position_indirect) {
                    if (is_array)
                        return OpAccessChain(input_f32, input_position, vertex, u32_zero_value,
                                             masked_index);
                    else
                        return OpAccessChain(input_f32, input_position, u32_zero_value,
                                             masked_index);
                } else {
                    if (is_array)
                        return OpAccessChain(input_f32, input_position, vertex, masked_index);
                    else
                        return OpAccessChain(input_f32, input_position, masked_index);
                }
            }()};
            const Id result{OpLoad(F32[1], pointer)};
            OpReturnValue(result);
            ++label_index;
        }
        for (size_t index = 0; index < IR::NUM_GENERICS; ++index) {
            if (!info.loads.Generic(index)) {
                continue;
            }
            AddLabel(labels[label_index]);
            const auto& generic{input_generics.at(index)};
            const Id generic_id{generic.id};
            if (!ValidId(generic_id)) {
                OpReturnValue(Const(0.0f));
                ++label_index;
                continue;
            }
            const Id pointer{
                is_array ? OpAccessChain(generic.pointer_type, generic_id, vertex, masked_index)
                         : OpAccessChain(generic.pointer_type, generic_id, masked_index)};
            const Id value{OpLoad(generic.component_type, pointer)};
            const Id result{[this, generic, value]() {
                switch (generic.load_op) {
                case InputGenericLoadOp::Bitcast:
                    return OpBitcast(F32[1], value);
                case InputGenericLoadOp::SToF:
                    return OpConvertSToF(F32[1], value);
                case InputGenericLoadOp::UToF:
                    return OpConvertUToF(F32[1], value);
                default:
                    return value;
                };
            }()};
            OpReturnValue(result);
            ++label_index;
        }
        AddLabel(end_block);
        OpUnreachable();
        OpFunctionEnd();
        return func;
    }};
    const auto make_store{[&] {
        // Tessellation control outputs are arrays indexed by the caller's
        // actual vertex, NOT by InvocationId. The IR already passes vertex
        // to EmitSetAttributeIndexed; use it for both full and split outputs.
        const bool is_array{stage == Stage::TessellationControl};
        const Id end_block{OpLabel()};
        const Id default_label{OpLabel()};

        const Id func_type_store{is_array ? TypeFunction(void_id, U32[1], F32[1], U32[1])
                                          : TypeFunction(void_id, U32[1], F32[1])};
        const Id func{OpFunction(void_id, spv::FunctionControlMask::MaskNone, func_type_store)};
        const Id offset{OpFunctionParameter(U32[1])};
        const Id store_value{OpFunctionParameter(F32[1])};
        const Id vertex{is_array ? OpFunctionParameter(U32[1]) : Id{}};
        AddLabel();
        const Id base_index{OpShiftRightArithmetic(U32[1], offset, Const(2U))};
        const Id masked_index{OpBitwiseAnd(U32[1], base_index, Const(3U))};
        const Id compare_index{OpShiftRightArithmetic(U32[1], base_index, Const(2U))};
        // Direct outputs remain declared, but an indexed write may only
        // target attributes listed by the actual guest output map.
        const bool indexed_position{
            info.indexed_stores.AnyComponent(IR::Attribute::PositionX) &&
            info.stores.AnyComponent(IR::Attribute::PositionX)};
        const auto indexed_generic = [&](size_t index) {
            return info.indexed_stores.Generic(index) && info.stores.Generic(index);
        };
        const bool indexed_clip_distances{
            info.indexed_stores.ClipDistances() && info.stores.ClipDistances()};
        std::vector<Sirit::Literal> literals;
        std::vector<Id> labels;
        if (indexed_position) {
            literals.push_back(static_cast<u32>(IR::Attribute::PositionX) >> 2);
            labels.push_back(OpLabel());
        }
        const u32 base_attribute_value = static_cast<u32>(IR::Attribute::Generic0X) >> 2;
        for (size_t index = 0; index < IR::NUM_GENERICS; ++index) {
            if (!indexed_generic(index)) {
                continue;
            }
            literals.push_back(base_attribute_value + static_cast<u32>(index));
            labels.push_back(OpLabel());
        }
        if (indexed_clip_distances) {
            if (profile.max_user_clip_distances >= 4) {
                literals.push_back(static_cast<u32>(IR::Attribute::ClipDistance0) >> 2);
                labels.push_back(OpLabel());
            }
            if (profile.max_user_clip_distances >= 8) {
                literals.push_back(static_cast<u32>(IR::Attribute::ClipDistance4) >> 2);
                labels.push_back(OpLabel());
            }
        }
        OpSelectionMerge(end_block, spv::SelectionControlMask::MaskNone);
        OpSwitch(compare_index, default_label, literals, labels);
        AddLabel(default_label);
        OpReturn();
        size_t label_index{0};
        if (indexed_position) {
            AddLabel(labels[label_index]);
            const Id pointer{is_array
                                 ? OpAccessChain(output_f32, output_position, vertex, masked_index)
                                 : OpAccessChain(output_f32, output_position, masked_index)};
            OpStore(pointer, store_value);
            OpReturn();
            ++label_index;
        }
        for (size_t index = 0; index < IR::NUM_GENERICS; ++index) {
            if (!indexed_generic(index)) {
                continue;
            }
            const auto& elements{output_generics[index]};
            // Full float4 output keeps its native indexed access path.
            // Transform feedback can split the same location into several
            // scalars/vectors with distinct OpVariable IDs and Component
            // decorations; indexing one four-component vector is invalid.
            AddLabel(labels[label_index]);
            if (elements[0].num_components == 4) {
                const Id pointer{is_array
                                     ? OpAccessChain(output_f32, elements[0].id, vertex, masked_index)
                                     : OpAccessChain(output_f32, elements[0].id, masked_index)};
                OpStore(pointer, store_value);
                OpReturn();
            } else {
                // Select the actual decorated output variable for each
                // generic component. Reject missing/overlapping partitions
                // at shader compilation rather than dropping a guest store.
                std::vector<Sirit::Literal> component_values;
                std::vector<Id> component_labels;
                for (u32 component = 0; component < 4; ++component) {
                    const auto& output{elements[component]};
                    if (!ValidId(output.id) || output.num_components == 0 ||
                        component < output.first_element ||
                        component - output.first_element >= output.num_components) {
                        throw NotImplementedException("Invalid transform feedback component");
                    }
                    component_values.push_back(component);
                    component_labels.push_back(OpLabel());
                }
                const Id merge_label{OpLabel()};
                OpSelectionMerge(merge_label, spv::SelectionControlMask::MaskNone);
                OpSwitch(masked_index, merge_label, component_values, component_labels);
                for (u32 component = 0; component < 4; ++component) {
                    AddLabel(component_labels[component]);
                    const auto& output{elements[component]};
                    const Id local_component{Const(component - output.first_element)};
                    const Id pointer{is_array
                                         ? OpAccessChain(output_f32, output.id, vertex, local_component)
                                         : OpAccessChain(output_f32, output.id, local_component)};
                    OpStore(pointer, store_value);
                    OpReturn();
                }
                AddLabel(merge_label);
                OpUnreachable();
            }
            ++label_index;
        }
        if (indexed_clip_distances) {
            if (profile.max_user_clip_distances >= 4) {
                AddLabel(labels[label_index]);
                const Id pointer{is_array
                                     ? OpAccessChain(output_f32, clip_distances, vertex, masked_index)
                                     : OpAccessChain(output_f32, clip_distances, masked_index)};
                OpStore(pointer, store_value);
                OpReturn();
                ++label_index;
            }
            if (profile.max_user_clip_distances >= 8) {
                AddLabel(labels[label_index]);
                const Id fixed_index{OpIAdd(U32[1], masked_index, Const(4U))};
                const Id pointer{is_array
                                     ? OpAccessChain(output_f32, clip_distances, vertex, fixed_index)
                                     : OpAccessChain(output_f32, clip_distances, fixed_index)};
                OpStore(pointer, store_value);
                OpReturn();
                ++label_index;
            }
        }
        AddLabel(end_block);
        OpUnreachable();
        OpFunctionEnd();
        return func;
    }};
    if (info.loads_indexed_attributes) {
        indexed_load_func = make_load();
    }
    if (info.stores_indexed_attributes) {
        indexed_store_func = make_store();
    }
}

void EmitContext::DefineWriteStorageCasLoopFunction(const Info& info) {
    // Match EmitWriteStorage{U,S}{8,16}: direct access also needs the matching storage-buffer
    // capability and descriptor aliasing. Otherwise this CAS helper is called and must exist.
    const bool direct_int8{profile.support_int8 && profile.support_storage_buffer_8bit &&
                           profile.support_descriptor_aliasing};
    const bool direct_int16{profile.support_int16 && profile.support_storage_buffer_16bit &&
                            profile.support_descriptor_aliasing};
    if ((direct_int8 || !info.uses_int8) && (direct_int16 || !info.uses_int16)) {
        return;
    }

    AddCapability(spv::Capability::VariablePointersStorageBuffer);

    const Id ptr_type{TypePointer(spv::StorageClass::StorageBuffer, U32[1])};
    const Id func_type{TypeFunction(void_id, ptr_type, U32[1], U32[1], U32[1])};
    const Id func{OpFunction(void_id, spv::FunctionControlMask::MaskNone, func_type)};
    const Id pointer{OpFunctionParameter(ptr_type)};
    const Id value{OpFunctionParameter(U32[1])};
    const Id bit_offset{OpFunctionParameter(U32[1])};
    const Id bit_count{OpFunctionParameter(U32[1])};

    AddLabel();
    const Id expected_var{
        AddLocalVariable(TypePointer(spv::StorageClass::Function, U32[1]), spv::StorageClass::Function)};
    OpStore(expected_var, OpLoad(U32[1], pointer));
    const Id scope_device{Const(1u)};
    const Id ordering_relaxed{u32_zero_value};
    const Id body_label{OpLabel()};
    const Id continue_label{OpLabel()};
    const Id endloop_label{OpLabel()};
    const Id beginloop_label{OpLabel()};
    OpBranch(beginloop_label);

    AddLabel(beginloop_label);
    OpLoopMerge(endloop_label, continue_label, spv::LoopControlMask::MaskNone);
    OpBranch(body_label);

    AddLabel(body_label);
    const Id expected_value{OpLoad(U32[1], expected_var)};
    const Id desired_value{OpBitFieldInsert(U32[1], expected_value, value, bit_offset, bit_count)};
    const Id actual_value{OpAtomicCompareExchange(U32[1], pointer, scope_device, ordering_relaxed,
                                                  ordering_relaxed, desired_value, expected_value)};
    OpStore(expected_var, actual_value);
    const Id store_successful{OpIEqual(U1, expected_value, actual_value)};
    OpBranchConditional(store_successful, endloop_label, continue_label);

    AddLabel(endloop_label);
    OpReturn();

    AddLabel(continue_label);
    OpBranch(beginloop_label);

    OpFunctionEnd();

    write_storage_cas_loop_func = func;
}

void EmitContext::DefineGlobalMemoryFunctions(const IR::Program& program) {
    const Info& info{program.info};
    if (!info.uses_global_memory || !profile.support_int64) {
        return;
    }
    if (Shader::Ampere::NativeSpirvCbufBoundsActive() && program.stage == Stage::Compute) {
        for (const auto& desc : info.storage_buffers_descriptors) {
            if (desc.cbuf_index >= cbufs.size()) {
                throw NotImplementedException("Global memory SSBO CBUF index out of range");
            }
            if ((desc.cbuf_offset & 7U) || desc.cbuf_offset > 65536U - 16U) {
                throw NotImplementedException("Native global memory SSBO CBUF offset outside buffer");
            }
        }
        if (!HasCompleteNativeQmdStorageRoutes(info)) {
            throw NotImplementedException("Native global memory SSBO routes incomplete or ambiguous");
        }
    }
    using DefPtr = Id StorageDefinitions::*;
    const Id zero{u32_zero_value};
    const auto define_body{[&](DefPtr ssbo_member, Id addr, Id element_pointer, u32 shift,
                               auto&& callback, u32 access_shift = 0) {
        AddLabel();
        const size_t num_buffers{info.storage_buffers_descriptors.size()};
        for (size_t index = 0; index < num_buffers; ++index) {
            const auto& ssbo{info.storage_buffers_descriptors[index]};
            const bool direct_qmd = Shader::Ampere::NativeSpirvCbufBoundsActive() &&
                IsDirectNativeQmdStorageBinding(info, static_cast<u32>(index));
            if (!IsNvnStorageBufferUsed(info, ssbo) && !direct_qmd) {
                // Reflection can contain sparse NVN slots and unrelated
                // direct SSBOs ahead of them, including native Compute.
                continue;
            }
            // A global descriptor reads an aligned two-word address followed
            // by a size word eight bytes later. Never emit an access chain
            // outside the 64 KiB guest CBUF or floor an unaligned offset.
            if (Shader::Ampere::NativeSpirvCbufBoundsActive() &&
                ((ssbo.cbuf_offset & 7U) != 0U ||
                 ssbo.cbuf_offset > 65536U - 16U)) {
                throw NotImplementedException(
                    "Native global memory SSBO CBUF offset outside buffer");
            }
            // Global pointers are reconstructed from a live CBUF's address
            // and size words. A missing or out-of-range CBUF cannot become a
            // valid SPIR-V pointer. Check before touching its array slot.
            if (ssbo.cbuf_index >= cbufs.size()) {
                throw NotImplementedException("Global memory SSBO CBUF index out of range");
            }
            if (Shader::Ampere::NativeSpirvCbufBoundsActive() &&
                (!Sirit::ValidId(cbufs[ssbo.cbuf_index].U32) ||
                 !Sirit::ValidId(cbufs[ssbo.cbuf_index].U32x2))) {
                throw NotImplementedException("Native global memory SSBO CBUF not bound");
            }
            const Id ssbo_addr_cbuf_offset{Const(ssbo.cbuf_offset / 8)};
            const Id ssbo_size_cbuf_offset{Const(ssbo.cbuf_offset / 4 + 2)};
            const Id ssbo_addr_pointer{OpAccessChain(
                uniform_types.U32x2, cbufs[ssbo.cbuf_index].U32x2, zero, ssbo_addr_cbuf_offset)};
            const Id ssbo_size_pointer{OpAccessChain(uniform_types.U32, cbufs[ssbo.cbuf_index].U32,
                                                     zero, ssbo_size_cbuf_offset)};

            const u64 ssbo_align_mask{~(profile.min_ssbo_alignment - 1U)};
            const Id unaligned_addr{OpBitcast(U64, OpLoad(U32[2], ssbo_addr_pointer))};
            const Id ssbo_addr{OpBitwiseAnd(U64, unaligned_addr, Constant(U64, ssbo_align_mask))};
            const Id ssbo_size{OpUConvert(U64, OpLoad(U32[1], ssbo_size_pointer))};
            const Id cond{[&] {
                if (!Shader::Ampere::NativeSpirvCbufBoundsActive()) {
                    // Preserve the original Maxwell/NS1 global accessor.
                    const Id ssbo_end{OpIAdd(U64, ssbo_addr, ssbo_size)};
                    return OpLogicalAnd(U1, OpUGreaterThanEqual(U1, addr, ssbo_addr),
                                        OpULessThan(U1, addr, ssbo_end));
                }
                // Ampere QMD3 global storage is authenticated against a
                // complete, known-size 49-bit descriptor before dispatch.
                // Checking only the first byte can still let an 8/16-byte
                // load or store cross the end of an SSBO. The shared emitter
                // then floors its byte offset to an element index, so also
                // refuse unaligned addresses instead of aliasing earlier data.
                // The original access width remains distinct from the U32 view
                // used to assemble a naturally aligned wide guest load.
                const u64 width = u64{1} << (access_shift ? access_shift : shift);
                const Id span{Constant(U64, width)};
                const Id byte_offset{OpISub(U64, addr, ssbo_addr)};
                const Id enough_bytes{OpUGreaterThanEqual(U1, ssbo_size, span)};
                const Id fully_covered{OpULessThanEqual(
                    U1, byte_offset, OpISub(U64, ssbo_size, span))};
                const u64 element_width = u64{1} << shift;
                const Id element_aligned{OpIEqual(
                    U1, OpBitwiseAnd(U64, byte_offset, Constant(U64, element_width - 1)),
                    Constant(U64, u64{0}))};
                const Id aligned{access_shift > shift
                    ? OpLogicalAnd(U1, element_aligned, OpIEqual(
                          U1, OpBitwiseAnd(U64, addr, Constant(U64, width - 1)),
                          Constant(U64, u64{0})))
                    : element_aligned};
                return OpLogicalAnd(
                    U1, OpUGreaterThanEqual(U1, addr, ssbo_addr),
                    OpLogicalAnd(
                        U1, enough_bytes, OpLogicalAnd(U1, fully_covered, aligned)));
            }()};
            const Id then_label{OpLabel()};
            const Id else_label{OpLabel()};
            OpSelectionMerge(else_label, spv::SelectionControlMask::MaskNone);
            OpBranchConditional(cond, then_label, else_label);
            AddLabel(then_label);
            const Id ssbo_id{ssbos[index].*ssbo_member};
            const Id ssbo_offset{OpUConvert(U32[1], OpISub(U64, addr, ssbo_addr))};
            const Id ssbo_index{OpShiftRightLogical(U32[1], ssbo_offset, Const(shift))};
            const Id ssbo_pointer{OpAccessChain(element_pointer, ssbo_id, zero, ssbo_index)};
            callback(ssbo_pointer, ssbo_id, ssbo_index);
            AddLabel(else_label);
        }
    }};
    const auto define_load{[&](DefPtr ssbo_member, Id element_pointer, Id type, u32 shift) {
        const Id function_type{TypeFunction(type, U64)};
        const Id func_id{OpFunction(type, spv::FunctionControlMask::MaskNone, function_type)};
        const Id addr{OpFunctionParameter(U64)};
        // A wide guest load can start at any word of a less-aligned binding.
        // Use the same routed SSBO for all words, with the original full access
        // width and guest natural alignment checked by the native QMD3 guard.
        const bool native_word_load = Shader::Ampere::NativeSpirvCbufBoundsActive() &&
                                      shift > 2 && profile.min_ssbo_alignment >= sizeof(u32);
        if (((!Shader::Ampere::NativeSpirvCbufBoundsActive() && shift > 2) ||
             native_word_load) && profile.min_ssbo_alignment < (1U << shift)) {
            const u32 count = 1U << (shift - 2);
            define_body(&StorageDefinitions::U32, addr, storage_types.U32.element, 2,
                        [&](Id, Id ssbo_id, Id word_index) {
                            std::array<Id, 4> words;
                            for (u32 i = 0; i < count; ++i) {
                                const Id index{i == 0 ? word_index
                                                      : OpIAdd(U32[1], word_index, Const(i))};
                                words[i] = OpLoad(
                                    U32[1],
                                    OpAccessChain(storage_types.U32.element, ssbo_id, zero, index));
                            }
                            OpReturnValue(
                                OpCompositeConstruct(type, std::span{words}.first(count)));
                        }, shift);
            OpReturnValue(ConstantNull(type));
            OpFunctionEnd();
            return func_id;
        }
        define_body(ssbo_member, addr, element_pointer, shift,
                    [&](Id ssbo_pointer, Id, Id) { OpReturnValue(OpLoad(type, ssbo_pointer)); });
        OpReturnValue(ConstantNull(type));
        OpFunctionEnd();
        return func_id;
    }};
    const auto define_write{[&](DefPtr ssbo_member, Id element_pointer, Id type, u32 shift) {
        const Id function_type{TypeFunction(void_id, U64, type)};
        const Id func_id{OpFunction(void_id, spv::FunctionControlMask::MaskNone, function_type)};
        const Id addr{OpFunctionParameter(U64)};
        const Id data{OpFunctionParameter(type)};
        // Mirror the wide-load owner: route once and check the full guest
        // access before writing any U32 word through the same SSBO.
        const bool native_word_store = Shader::Ampere::NativeSpirvCbufBoundsActive() &&
                                       shift > 2 && profile.min_ssbo_alignment >= sizeof(u32);
        if (((!Shader::Ampere::NativeSpirvCbufBoundsActive() && shift > 2) ||
             native_word_store) && profile.min_ssbo_alignment < (1U << shift)) {
            const u32 count = 1U << (shift - 2);
            define_body(&StorageDefinitions::U32, addr, storage_types.U32.element, 2,
                        [&](Id, Id ssbo_id, Id word_index) {
                            for (u32 i = 0; i < count; ++i) {
                                const Id index{i == 0 ? word_index
                                                      : OpIAdd(U32[1], word_index, Const(i))};
                                OpStore(
                                    OpAccessChain(storage_types.U32.element, ssbo_id, zero, index),
                                    OpCompositeExtract(U32[1], data, i));
                            }
                            OpReturn();
                        }, shift);
            OpReturn();
            OpFunctionEnd();
            return func_id;
        }
        define_body(ssbo_member, addr, element_pointer, shift, [&](Id ssbo_pointer, Id, Id) {
            OpStore(ssbo_pointer, data);
            OpReturn();
        });
        OpReturn();
        OpFunctionEnd();
        return func_id;
    }};
    const auto define{
        [&](DefPtr ssbo_member, const StorageTypeDefinition& type_def, Id type, size_t size) {
            const Id element_type{type_def.element};
            const u32 shift{static_cast<u32>(std::countr_zero(size))};
            const Id load_func{define_load(ssbo_member, element_type, type, shift)};
            const Id write_func{define_write(ssbo_member, element_type, type, shift)};
            return std::make_pair(load_func, write_func);
        }};
    std::tie(load_global_func_u32, write_global_func_u32) =
        define(&StorageDefinitions::U32, storage_types.U32, U32[1], sizeof(u32));
    std::tie(load_global_func_u32x2, write_global_func_u32x2) =
        define(&StorageDefinitions::U32x2, storage_types.U32x2, U32[2], sizeof(u32[2]));
    std::tie(load_global_func_u32x4, write_global_func_u32x4) =
        define(&StorageDefinitions::U32x4, storage_types.U32x4, U32[4], sizeof(u32[4]));
    const bool uses_global_u16 = std::ranges::any_of(program.blocks, [](const IR::Block* block) {
        return std::ranges::any_of(block->Instructions(), [](const IR::Inst& inst) {
            return inst.GetOpcode() == IR::Opcode::WriteGlobalU16;
        });
    });
    if (uses_global_u16 && profile.support_int16 && profile.support_storage_buffer_16bit &&
        profile.support_descriptor_aliasing) {
        write_global_func_u16 =
            define_write(&StorageDefinitions::U16, storage_types.U16.element, U16, sizeof(u16));
    }
    if (std::ranges::any_of(program.blocks, [](const IR::Block* block) {
            return std::ranges::any_of(block->Instructions(), [](const IR::Inst& inst) {
                return inst.GetOpcode() == IR::Opcode::GlobalAtomicCompareExchange32;
            });
        })) {
        const Id function_type{TypeFunction(U32[1], U64, U32[1], U32[1])};
        atomic_cas_global_func_u32 =
            OpFunction(U32[1], spv::FunctionControlMask::MaskNone, function_type);
        const Id address{OpFunctionParameter(U64)};
        const Id comparator{OpFunctionParameter(U32[1])};
        const Id value{OpFunctionParameter(U32[1])};
        const Id scope{Const(static_cast<u32>(spv::Scope::Device))};
        define_body(&StorageDefinitions::U32, address, storage_types.U32.element, 2,
                    [&](Id pointer, Id, Id) {
                        OpReturnValue(OpAtomicCompareExchange(U32[1], pointer, scope,
                                                              u32_zero_value, u32_zero_value,
                                                              value, comparator));
                    });
        // Out-of-range global addresses have no backing SSBO. Mirror the
        // generic guest-memory fallback (report the comparator) to avoid
        // spinning in a guest CAS retry loop. Native QMD3 never relies on
        // this fallback: it first rewrites a proven pointer to Storage CAS
        // and checks the live SSBO extent before Vulkan submission.
        OpReturnValue(comparator);
        OpFunctionEnd();
    }
}

void EmitContext::DefineRescalingInput(const Info& info) {
    if (!info.uses_rescaling_uniform) {
        return;
    }
    if (profile.unified_descriptor_binding) {
        DefineRescalingInputPushConstant();
    } else {
        DefineRescalingInputUniformConstant();
    }
}

void EmitContext::DefineRescalingInputPushConstant() {
    boost::container::static_vector<Id, 3> members{};
    u32 member_index{0};

    rescaling_textures_type = TypeLaidOutArray(U32[1], 4u, 4u);
    members.push_back(rescaling_textures_type);
    rescaling_textures_member_index = member_index++;

    rescaling_images_type = TypeLaidOutArray(U32[1], NUM_IMAGE_SCALING_WORDS, 4u);
    members.push_back(rescaling_images_type);
    rescaling_images_member_index = member_index++;

    if (stage != Stage::Compute) {
        members.push_back(F32[1]);
        rescaling_downfactor_member_index = member_index++;
    }
    const Id push_constant_struct{TypeStruct(std::span(members.data(), members.size()))};
    Decorate(push_constant_struct, spv::Decoration::Block);
    Name(push_constant_struct, "ResolutionInfo");

    MemberDecorate(push_constant_struct, rescaling_textures_member_index, spv::Decoration::Offset,
                   static_cast<u32>(offsetof(RescalingLayout, rescaling_textures)));
    MemberName(push_constant_struct, rescaling_textures_member_index, "rescaling_textures");

    MemberDecorate(push_constant_struct, rescaling_images_member_index, spv::Decoration::Offset,
                   static_cast<u32>(offsetof(RescalingLayout, rescaling_images)));
    MemberName(push_constant_struct, rescaling_images_member_index, "rescaling_images");

    if (stage != Stage::Compute) {
        MemberDecorate(push_constant_struct, rescaling_downfactor_member_index,
                       spv::Decoration::Offset,
                       static_cast<u32>(offsetof(RescalingLayout, down_factor)));
        MemberName(push_constant_struct, rescaling_downfactor_member_index, "down_factor");
    }
    const Id pointer_type{TypePointer(spv::StorageClass::PushConstant, push_constant_struct)};
    rescaling_push_constants = AddGlobalVariable(pointer_type, spv::StorageClass::PushConstant);
    Name(rescaling_push_constants, "rescaling_push_constants");

    if (profile.supported_spirv >= 0x00010400) {
        interfaces.push_back(rescaling_push_constants);
    }
}

void EmitContext::DefineRescalingInputUniformConstant() {
    const Id pointer_type{TypePointer(spv::StorageClass::UniformConstant, F32[4])};
    rescaling_uniform_constant =
        AddGlobalVariable(pointer_type, spv::StorageClass::UniformConstant);
    Decorate(rescaling_uniform_constant, spv::Decoration::Location, 0u);

    if (profile.supported_spirv >= 0x00010400) {
        interfaces.push_back(rescaling_uniform_constant);
    }
}

void EmitContext::DefineRenderArea(const Info& info) {
    if (!info.uses_render_area) {
        return;
    }

    if (profile.unified_descriptor_binding) {
        boost::container::static_vector<Id, 1> members{};
        u32 member_index{0};

        members.push_back(F32[4]);
        render_are_member_index = member_index++;

        const Id push_constant_struct{TypeStruct(std::span(members.data(), members.size()))};
        Decorate(push_constant_struct, spv::Decoration::Block);
        Name(push_constant_struct, "RenderAreaInfo");

        MemberDecorate(push_constant_struct, render_are_member_index, spv::Decoration::Offset, 0);
        MemberName(push_constant_struct, render_are_member_index, "render_area");

        const Id pointer_type{TypePointer(spv::StorageClass::PushConstant, push_constant_struct)};
        render_area_push_constant =
            AddGlobalVariable(pointer_type, spv::StorageClass::PushConstant);
        Name(render_area_push_constant, "render_area_push_constants");

        if (profile.supported_spirv >= 0x00010400) {
            interfaces.push_back(render_area_push_constant);
        }
    }
}

void EmitContext::DefineConstantBuffers(const Info& info, u32& binding) {
    if (info.constant_buffer_descriptors.empty()) {
        return;
    }
    if (!profile.support_descriptor_aliasing) {
        DefineConstBuffers(*this, info, &UniformDefinitions::U32x4, binding, U32[4], 'u',
                           sizeof(u32[4]));
        for (const ConstantBufferDescriptor& desc : info.constant_buffer_descriptors) {
            binding += desc.count;
        }
        return;
    }
    IR::Type types{info.used_constant_buffer_types | info.used_indirect_cbuf_types};
    if (info.uses_global_memory && Shader::Ampere::NativeSpirvCbufBoundsActive()) {
        // The native global address router reads both u32 size and u32x2
        // address views from its live CBUF regardless of guest ALU types.
        // Without both SPIR-V pointer types, OpAccessChain has type ID 0.
        // Keep the original Maxwell/NS1 descriptor selection unchanged.
        types |= IR::Type::U32 | IR::Type::U32x2;
    }
    if (True(types & IR::Type::U8)) {
        if (profile.support_int8 && profile.support_uniform_and_storage_buffer_8bit) {
            DefineConstBuffers(*this, info, &UniformDefinitions::U8, binding, U8, 'u', sizeof(u8));
            DefineConstBuffers(*this, info, &UniformDefinitions::S8, binding, S8, 's', sizeof(s8));
        } else {
            types |= IR::Type::U32;
        }
    }
    if (True(types & IR::Type::U16)) {
        if (profile.support_int16 && profile.support_uniform_and_storage_buffer_16bit) {
            DefineConstBuffers(*this, info, &UniformDefinitions::U16, binding, U16, 'u',
                               sizeof(u16));
            DefineConstBuffers(*this, info, &UniformDefinitions::S16, binding, S16, 's',
                               sizeof(s16));
        } else {
            types |= IR::Type::U32;
        }
    }
    if (True(types & IR::Type::U32)) {
        DefineConstBuffers(*this, info, &UniformDefinitions::U32, binding, U32[1], 'u',
                           sizeof(u32));
    }
    if (True(types & IR::Type::F32)) {
        DefineConstBuffers(*this, info, &UniformDefinitions::F32, binding, F32[1], 'f',
                           sizeof(f32));
    }
    if (True(types & IR::Type::U32x2)) {
        DefineConstBuffers(*this, info, &UniformDefinitions::U32x2, binding, U32[2], 'u',
                           sizeof(u32[2]));
    }
    binding += static_cast<u32>(info.constant_buffer_descriptors.size());
}

void EmitContext::DefineConstantBufferIndirectFunctions(const Info& info) {
    if (!info.uses_cbuf_indirect) {
        return;
    }
    const auto make_accessor{[&](Id buffer_type, Id UniformDefinitions::*member_ptr,
                                  u32 bytes_per_element) {
        const Id func_type{TypeFunction(buffer_type, U32[1], U32[1])};
        const Id func{OpFunction(buffer_type, spv::FunctionControlMask::MaskNone, func_type)};
        const Id binding{OpFunctionParameter(U32[1])};
        const Id offset{OpFunctionParameter(U32[1])};

        AddLabel();

        const Id merge_label{OpLabel()};
        const Id uniform_type{uniform_types.*member_ptr};

        // Keep Maxwell/NS1 indirect CBUF emission BYTE-FOR-BYTE equivalent
        // to the pinned upstream owner. Native QMD3 uses a scoped selector;
        // a sparse Maxwell descriptor mask alone must NEVER activate it.
        if (!Shader::Ampere::NativeSpirvCbufBoundsActive()) {
            std::array<Id, Info::MAX_INDIRECT_CBUFS> buf_labels;
            std::array<Sirit::Literal, Info::MAX_INDIRECT_CBUFS> buf_literals;
            for (u32 i = 0; i < Info::MAX_INDIRECT_CBUFS; i++) {
                buf_labels[i] = OpLabel();
                buf_literals[i] = Sirit::Literal{i};
            }
            OpSelectionMerge(merge_label, spv::SelectionControlMask::MaskNone);
            OpSwitch(binding, buf_labels[0], buf_literals, buf_labels);
            for (u32 i = 0; i < Info::MAX_INDIRECT_CBUFS; i++) {
                AddLabel(buf_labels[i]);
                const Id cbuf{cbufs[i].*member_ptr};
                const Id access_chain{OpAccessChain(uniform_type, cbuf, u32_zero_value, offset)};
                const Id result{OpLoad(buffer_type, access_chain)};
                OpReturnValue(result);
            }
            AddLabel(merge_label);
            OpUnreachable();
            OpFunctionEnd();
            return func;
        }

        // Native graphics retains the collector's fourteen indirect banks.
        // Native compute uses the eight-bank QMD3 launch layout instead.
        // Direct graphics banks 14..17 do not extend the indirect selector.
        const u32 bank_limit = stage == Stage::Compute
            ? Shader::Ampere::kNativeQmdIndirectCbufBanks
            : static_cast<u32>(Info::MAX_INDIRECT_CBUFS);
        std::array<Id, Info::MAX_INDIRECT_CBUFS> buf_labels{};
        std::array<Sirit::Literal, Info::MAX_INDIRECT_CBUFS> buf_literals{};
        std::array<u32, Info::MAX_INDIRECT_CBUFS> bank_indices{};
        u32 bank_count{};
        for (u32 bank = 0; bank < bank_limit; ++bank) {
            if (!(info.constant_buffer_mask & (u32{1} << bank))) continue;
            if (!Sirit::ValidId(cbufs[bank].*member_ptr)) {
                throw NotImplementedException("Indirect native CBUF has no declared uniform");
            }
            buf_labels[bank_count] = OpLabel();
            buf_literals[bank_count] = Sirit::Literal{bank};
            bank_indices[bank_count] = bank;
            ++bank_count;
        }
        if (!bank_count)
            throw std::runtime_error("Indirect CBUF has no reflected uniform banks");

        // A complete graphics mask must use the same native offset and
        // invalid-selector handling as a sparse compute mask. The Maxwell
        // compatibility default above is deliberately confined to NS1.
        const Id invalid_label{OpLabel()};
        const Id valid_offset{OpULessThan(
            U1, offset, Const(0x10000U / bytes_per_element))};
        const Id selector{OpSelect(U32[1], valid_offset, binding, Const(~u32{0}))};
        OpSelectionMerge(merge_label, spv::SelectionControlMask::MaskNone);
        OpSwitch(selector, invalid_label,
                 std::span{buf_literals}.first(bank_count),
                 std::span{buf_labels}.first(bank_count));
        for (u32 i = 0; i < bank_count; ++i) {
            AddLabel(buf_labels[i]);
            const Id cbuf{cbufs[bank_indices[i]].*member_ptr};
            const Id access_chain{OpAccessChain(uniform_type, cbuf, u32_zero_value, offset)};
            const Id result{OpLoad(buffer_type, access_chain)};
            OpReturnValue(result);
        }
        AddLabel(invalid_label);
        OpReturnValue(ConstantNull(buffer_type));
        AddLabel(merge_label);
        OpUnreachable();
        OpFunctionEnd();
        return func;
    }};
    IR::Type types{info.used_indirect_cbuf_types};
    bool supports_aliasing = profile.support_descriptor_aliasing;
    if (supports_aliasing && True(types & IR::Type::U8)) {
        if (profile.support_int8 && profile.support_uniform_and_storage_buffer_8bit) {
            load_const_func_u8 = make_accessor(U8, &UniformDefinitions::U8, 1);
        } else {
            types |= IR::Type::U32;
        }
    }
    if (supports_aliasing && True(types & IR::Type::U16)) {
        if (profile.support_int16 && profile.support_uniform_and_storage_buffer_16bit) {
            load_const_func_u16 = make_accessor(U16, &UniformDefinitions::U16, 2);
        } else {
            types |= IR::Type::U32;
        }
    }
    if (supports_aliasing && True(types & IR::Type::F32)) {
        load_const_func_f32 = make_accessor(F32[1], &UniformDefinitions::F32, 4);
    }
    if (supports_aliasing && True(types & IR::Type::U32)) {
        load_const_func_u32 = make_accessor(U32[1], &UniformDefinitions::U32, 4);
    }
    if (supports_aliasing && True(types & IR::Type::U32x2)) {
        load_const_func_u32x2 = make_accessor(U32[2], &UniformDefinitions::U32x2, 8);
    }
    if (!supports_aliasing || True(types & IR::Type::U32x4)) {
        load_const_func_u32x4 = make_accessor(U32[4], &UniformDefinitions::U32x4, 16);
    }
}

void EmitContext::DefineStorageBuffers(const Info& info, u32& binding) {
    if (info.storage_buffers_descriptors.empty()) {
        return;
    }
    // Global-memory fallback indexes the historical NVN descriptor vector,
    // not flattened array elements. Do not silently route mixed layouts to
    // the wrong SSBO; the direct storage path supports flattened arrays.
    u32 storage_count{};
    for (const auto& descriptor : info.storage_buffers_descriptors) {
        if (!descriptor.count || descriptor.count > Info::MAX_SSBOS - storage_count ||
            (info.uses_global_memory && descriptor.count != 1)) {
            throw NotImplementedException("Unsupported global or flattened SSBO layout");
        }
        storage_count += descriptor.count;
    }
    native_storage_cbuf_bank.fill(0);
    native_storage_cbuf_offset.fill(0);
    native_storage_bounds_ready.fill(false);
    if (Shader::Ampere::NativeSpirvCbufBoundsActive()) {
        u32 flat{};
        for (const auto& descriptor : info.storage_buffers_descriptors) {
            for (u32 element = 0; element < descriptor.count; ++element) {
                if (flat < native_storage_bounds_ready.size()) {
                    native_storage_cbuf_bank[flat] = descriptor.cbuf_index;
                    native_storage_cbuf_offset[flat] = descriptor.cbuf_offset;
                    native_storage_bounds_ready[flat] = true;
                }
                ++flat;
            }
        }
    }
    AddExtension("SPV_KHR_storage_buffer_storage_class");

    IR::Type used_types{profile.support_descriptor_aliasing ? info.used_storage_buffer_types
                                                            : IR::Type::U32};
    used_types |= IR::Type::U32;
    if (info.uses_global_memory && Shader::Ampere::NativeSpirvCbufBoundsActive()) {
        // DefineGlobalMemoryFunctions emits scalar, x2 and x4
        // load/store accessors even when the program only executes a
        // scalar CAS. Those helpers require all three typed SSBO views.
        // Otherwise Sirit sees an invalid result type before spirv-val.
        used_types |= IR::Type::U32x2 | IR::Type::U32x4;
    }
    if (profile.support_int8 && profile.support_storage_buffer_8bit &&
        True(used_types & IR::Type::U8)) {
        DefineSsbos(*this, storage_types.U8, &StorageDefinitions::U8, info, binding, U8,
                    sizeof(u8));
        DefineSsbos(*this, storage_types.S8, &StorageDefinitions::S8, info, binding, S8,
                    sizeof(u8));
    }
    if (profile.support_int16 && profile.support_storage_buffer_16bit &&
        True(used_types & IR::Type::U16)) {
        DefineSsbos(*this, storage_types.U16, &StorageDefinitions::U16, info, binding, U16,
                    sizeof(u16));
        DefineSsbos(*this, storage_types.S16, &StorageDefinitions::S16, info, binding, S16,
                    sizeof(u16));
    }
    if (True(used_types & IR::Type::U32)) {
        DefineSsbos(*this, storage_types.U32, &StorageDefinitions::U32, info, binding, U32[1],
                    sizeof(u32));
    }
    if (True(used_types & IR::Type::F32)) {
        DefineSsbos(*this, storage_types.F32, &StorageDefinitions::F32, info, binding, F32[1],
                    sizeof(f32));
    }
    if (True(used_types & IR::Type::U64)) {
        DefineSsbos(*this, storage_types.U64, &StorageDefinitions::U64, info, binding, U64,
                    sizeof(u64));
    }
    if (True(used_types & IR::Type::U32x2)) {
        DefineSsbos(*this, storage_types.U32x2, &StorageDefinitions::U32x2, info, binding, U32[2],
                    sizeof(u32[2]));
    }
    if (True(used_types & IR::Type::U32x4)) {
        DefineSsbos(*this, storage_types.U32x4, &StorageDefinitions::U32x4, info, binding, U32[4],
                    sizeof(u32[4]));
    }
    for (const StorageBufferDescriptor& desc : info.storage_buffers_descriptors) {
        binding += desc.count;
    }
    const bool needs_function{
        info.uses_global_increment || info.uses_global_decrement || info.uses_atomic_f32_add ||
        info.uses_atomic_f16x2_add || info.uses_atomic_f16x2_min || info.uses_atomic_f16x2_max ||
        info.uses_atomic_f32x2_add || info.uses_atomic_f32x2_min || info.uses_atomic_f32x2_max};
    if (needs_function) {
        AddCapability(spv::Capability::VariablePointersStorageBuffer);
    }
    if (info.uses_global_increment) {
        increment_cas_ssbo = CasLoop(*this, Operation::Increment, storage_types.U32.array,
                                     storage_types.U32.element, U32[1], U32[1], spv::Scope::Device);
    }
    if (info.uses_global_decrement) {
        decrement_cas_ssbo = CasLoop(*this, Operation::Decrement, storage_types.U32.array,
                                     storage_types.U32.element, U32[1], U32[1], spv::Scope::Device);
    }
    if (info.uses_atomic_f32_add) {
        f32_add_cas = CasLoop(*this, Operation::FPAdd, storage_types.U32.array,
                              storage_types.U32.element, F32[1], U32[1], spv::Scope::Device);
        // Compute only: in a fragment shader helper invocations count as active.
        if (stage == Stage::Compute && has_unread_storage_f32_add &&
            profile.SupportsSubgroupStage(stage) && profile.support_vote &&
            profile.support_subgroup_ballot && profile.support_subgroup_arithmetic) {
            AddCapability(spv::Capability::GroupNonUniform);
            AddCapability(spv::Capability::GroupNonUniformVote);
            AddCapability(spv::Capability::GroupNonUniformBallot);
            AddCapability(spv::Capability::GroupNonUniformArithmetic);
            if (subgroup_local_invocation_id.value == 0) {
                subgroup_local_invocation_id =
                    DefineInput(*this, U32[1], false, spv::BuiltIn::SubgroupLocalInvocationId);
            }
            f32_add_subgroup = SubgroupF32Add(*this, f32_add_cas, storage_types.U32.array);
        }
    }
    if (info.uses_atomic_f16x2_add) {
        f16x2_add_cas = CasLoop(*this, Operation::FPAdd, storage_types.U32.array,
                                storage_types.U32.element, F16[2], U32[1], spv::Scope::Device);
    }
    if (info.uses_atomic_f16x2_min) {
        f16x2_min_cas = CasLoop(*this, Operation::FPMin, storage_types.U32.array,
                                storage_types.U32.element, F16[2], U32[1], spv::Scope::Device);
    }
    if (info.uses_atomic_f16x2_max) {
        f16x2_max_cas = CasLoop(*this, Operation::FPMax, storage_types.U32.array,
                                storage_types.U32.element, F16[2], U32[1], spv::Scope::Device);
    }
    if (info.uses_atomic_f32x2_add) {
        f32x2_add_cas = CasLoop(*this, Operation::FPAdd, storage_types.U32.array,
                                storage_types.U32.element, F32[2], U32[1], spv::Scope::Device);
    }
    if (info.uses_atomic_f32x2_min) {
        f32x2_min_cas = CasLoop(*this, Operation::FPMin, storage_types.U32.array,
                                storage_types.U32.element, F32[2], U32[1], spv::Scope::Device);
    }
    if (info.uses_atomic_f32x2_max) {
        f32x2_max_cas = CasLoop(*this, Operation::FPMax, storage_types.U32.array,
                                storage_types.U32.element, F32[2], U32[1], spv::Scope::Device);
    }
}

void EmitContext::DefineTextureBuffers(const Info& info, u32& binding) {
    if (info.texture_buffer_descriptors.empty()) {
        return;
    }
    const spv::ImageFormat format{spv::ImageFormat::Unknown};
    image_buffer_type = TypeImage(F32[1], spv::Dim::Buffer, 0U, false, false, 1, format);

    const Id pointer_type{TypePointer(spv::StorageClass::UniformConstant, image_buffer_type)};
    texture_buffers.reserve(info.texture_buffer_descriptors.size());
    for (const TextureBufferDescriptor& desc : info.texture_buffer_descriptors) {
        if (desc.count == 0) {
            throw NotImplementedException("Empty texture buffer descriptor array");
        }
        // Scalar descriptors retain the exact Maxwell type; arrays are
        // real SPIR-V OpTypeArray variables, matching the Vulkan count.
        const Id type{DescType(*this, image_buffer_type, pointer_type, desc.count)};
        const Id id{AddGlobalVariable(type, spv::StorageClass::UniformConstant)};
        Decorate(id, spv::Decoration::Binding, binding);
        Decorate(id, spv::Decoration::DescriptorSet, 0U);
        Name(id, NameOf(stage, desc, "texbuf"));
        texture_buffers.push_back({
            .id = id,
            .count = desc.count,
        });
        if (profile.supported_spirv >= 0x00010400) {
            interfaces.push_back(id);
        }
        ++binding;
    }
}

void EmitContext::DefineImageBuffers(const Info& info, u32& binding) {
    image_buffers.reserve(info.image_buffer_descriptors.size());
    for (const ImageBufferDescriptor& desc : info.image_buffer_descriptors) {
        const spv::ImageFormat format{GetImageFormat(desc.format)};
        const StorageSampled sampled{StorageSampledOf(desc.format, desc.is_integer)};
        const Id sampled_type{StorageSampledType(*this, sampled)};
        const Id image_type{
            TypeImage(sampled_type, spv::Dim::Buffer, false, false, false, 2, format)};
        // The declared type needs these whether or not an instruction still uses it.
        AddCapability(spv::Capability::ImageBuffer);
        if (NeedsExtendedFormats(format)) {
            AddCapability(spv::Capability::StorageImageExtendedFormats);
        }
        const Id pointer_type{TypePointer(spv::StorageClass::UniformConstant, image_type)};
        if (desc.count == 0) {
            throw NotImplementedException("Empty image buffer descriptor array");
        }
        const Id desc_type{DescType(*this, image_type, pointer_type, desc.count)};
        const Id id{AddGlobalVariable(desc_type, spv::StorageClass::UniformConstant)};
        Decorate(id, spv::Decoration::Binding, binding);
        Decorate(id, spv::Decoration::DescriptorSet, 0U);
        Name(id, NameOf(stage, desc, "imgbuf"));
        if (requires_coherent_image_memory) {
            Decorate(id, spv::Decoration::Coherent);
        }
        image_buffers.push_back({
            .id = id,
            .image_type = image_type,
            .pointer_type = pointer_type,
            .count = desc.count,
            .is_integer = sampled != StorageSampled::Float,
            .is_signed = sampled == StorageSampled::Signed,
        });
        if (profile.supported_spirv >= 0x00010400) {
            interfaces.push_back(id);
        }
        ++binding;
    }
}

void EmitContext::DefineTextures(const Info& info, u32& binding, u32& scaling_index) {
    textures.reserve(info.texture_descriptors.size());
    for (const TextureDescriptor& desc : info.texture_descriptors) {
        const Id image_type{ImageType(*this, desc)};
        // Declared from the descriptor: dead code elimination may have removed every
        // instruction that samples it, and the info pass sets uses_sampled_1d from those.
        if (Is1D(desc.type)) {
            AddCapability(spv::Capability::Sampled1D);
        }
        const Id sampled_type{TypeSampledImage(image_type)};
        const Id pointer_type{TypePointer(spv::StorageClass::UniformConstant, sampled_type)};
        const Id desc_type{DescType(*this, sampled_type, pointer_type, desc.count)};
        const Id id{AddGlobalVariable(desc_type, spv::StorageClass::UniformConstant)};
        Decorate(id, spv::Decoration::Binding, binding);
        Decorate(id, spv::Decoration::DescriptorSet, 0U);
        Name(id, NameOf(stage, desc, "tex"));
        textures.push_back({
            .id = id,
            .sampled_type = sampled_type,
            .pointer_type = pointer_type,
            .image_type = image_type,
            .count = desc.count,
            .is_multisample = desc.is_multisample,
            .is_integer = desc.is_integer,
        });
        if (profile.supported_spirv >= 0x00010400) {
            interfaces.push_back(id);
        }
        ++binding;
        ++scaling_index;
    }
    if (info.uses_atomic_image_u32) {
        image_u32 = TypePointer(spv::StorageClass::Image, U32[1]);
    }
}

void EmitContext::DefineImages(const Info& info, u32& binding, u32& scaling_index) {
    images.reserve(info.image_descriptors.size());
    for (const ImageDescriptor& desc : info.image_descriptors) {
        const StorageSampled sampled{StorageSampledOf(desc.format, desc.is_integer)};
        const Id sampled_type{StorageSampledType(*this, sampled)};
        const Id image_type{ImageType(*this, desc, sampled_type)};
        // From the declared type, used by an instruction or not.
        if (NeedsExtendedFormats(GetImageFormat(desc.format))) {
            AddCapability(spv::Capability::StorageImageExtendedFormats);
        }
        if (Is1D(desc.type)) {
            AddCapability(spv::Capability::Image1D);
        }
        const Id pointer_type{TypePointer(spv::StorageClass::UniformConstant, image_type)};
        if (desc.count == 0) {
            throw NotImplementedException("Empty image descriptor array");
        }
        const Id desc_type{DescType(*this, image_type, pointer_type, desc.count)};
        const Id id{AddGlobalVariable(desc_type, spv::StorageClass::UniformConstant)};
        Decorate(id, spv::Decoration::Binding, binding);
        Decorate(id, spv::Decoration::DescriptorSet, 0U);
        Name(id, NameOf(stage, desc, "img"));
        if (requires_coherent_image_memory) {
            Decorate(id, spv::Decoration::Coherent);
        }
        images.push_back({
            .id = id,
            .image_type = image_type,
            .pointer_type = pointer_type,
            .count = desc.count,
            .is_integer = sampled != StorageSampled::Float,
            .is_signed = sampled == StorageSampled::Signed,
        });
        if (profile.supported_spirv >= 0x00010400) {
            interfaces.push_back(id);
        }
        ++binding;
        ++scaling_index;
    }
}

void EmitContext::DefineInputs(const IR::Program& program) {
    const Info& info{program.info};
    const VaryingState loads{info.loads.mask | info.passthrough.mask};

    if (info.uses_workgroup_id) {
        workgroup_id = DefineInput(*this, U32[3], false, spv::BuiltIn::WorkgroupId);
    }
    if (info.uses_local_invocation_id ||
        ((stage == Stage::Task || stage == Stage::Mesh) && info.uses_subgroup_invocation_id)) {
        local_invocation_id = DefineInput(*this, U32[3], false, spv::BuiltIn::LocalInvocationId);
    }
    // A tessellation control program indexes its outputs by the invocation ID, also when it
    // never reads the ID itself.
    if (info.uses_invocation_id || stage == Stage::TessellationControl) {
        invocation_id = DefineInput(*this, U32[1], false, spv::BuiltIn::InvocationId);
    }
    if (info.uses_invocation_info &&
        (stage == Shader::Stage::TessellationControl || stage == Shader::Stage::TessellationEval)) {
        patch_vertices_in = DefineInput(*this, U32[1], false, spv::BuiltIn::PatchVertices);
    }
    if (info.uses_sample_mask) {
        input_sample_mask = DefineInput(*this, TypeArray(U32[1], Const(1U)), false,
                                       spv::BuiltIn::SampleMask);
    }
    if (info.uses_sample_id) {
        sample_id = DefineInput(*this, U32[1], false, spv::BuiltIn::SampleId);
        if (stage == Stage::Fragment) {
            Decorate(sample_id, spv::Decoration::Flat);
        }
    }
    if (info.uses_is_helper_invocation) {
        is_helper_invocation = DefineInput(*this, U1, false, spv::BuiltIn::HelperInvocation);
    }
    if (info.uses_subgroup_mask && profile.SupportsSubgroupStage(stage)) {
        subgroup_mask_eq = DefineInput(*this, U32[4], false, spv::BuiltIn::SubgroupEqMaskKHR);
        subgroup_mask_lt = DefineInput(*this, U32[4], false, spv::BuiltIn::SubgroupLtMaskKHR);
        subgroup_mask_le = DefineInput(*this, U32[4], false, spv::BuiltIn::SubgroupLeMaskKHR);
        subgroup_mask_gt = DefineInput(*this, U32[4], false, spv::BuiltIn::SubgroupGtMaskKHR);
        subgroup_mask_ge = DefineInput(*this, U32[4], false, spv::BuiltIn::SubgroupGeMaskKHR);
        if (stage == Stage::Fragment) {
            Decorate(subgroup_mask_eq, spv::Decoration::Flat);
            Decorate(subgroup_mask_lt, spv::Decoration::Flat);
            Decorate(subgroup_mask_le, spv::Decoration::Flat);
            Decorate(subgroup_mask_gt, spv::Decoration::Flat);
            Decorate(subgroup_mask_ge, spv::Decoration::Flat);
        }
    }
    if ((info.uses_fswzadd || info.uses_subgroup_invocation_id || info.uses_subgroup_shuffles ||
         (profile.warp_size_potentially_larger_than_guest &&
          (info.uses_subgroup_vote || info.uses_subgroup_mask))) &&
        profile.SupportsSubgroupStage(stage)) {
        AddCapability(spv::Capability::GroupNonUniform);
        subgroup_local_invocation_id =
            DefineInput(*this, U32[1], false, spv::BuiltIn::SubgroupLocalInvocationId);
        if (stage == Stage::Fragment) {
            Decorate(subgroup_local_invocation_id, spv::Decoration::Flat);
        }
    }
    if (info.uses_fswzadd) {
        const Id f32_one{Const(1.0f)};
        const Id f32_minus_one{Const(-1.0f)};
        const Id f32_zero{Const(0.0f)};
        fswzadd_lut_a = ConstantComposite(F32[4], f32_minus_one, f32_one, f32_minus_one, f32_zero);
        fswzadd_lut_b =
            ConstantComposite(F32[4], f32_minus_one, f32_minus_one, f32_one, f32_minus_one);
    }
    if (loads[IR::Attribute::PrimitiveId]) {
        primitive_id = DefineInput(*this, U32[1], false, spv::BuiltIn::PrimitiveId);
        if (stage == Stage::Fragment) {
            Decorate(primitive_id, spv::Decoration::Flat);
        }
    }
    if (loads[IR::Attribute::Layer]) {
        AddCapability(spv::Capability::Geometry);
        layer = DefineInput(*this, U32[1], false, spv::BuiltIn::Layer);
        Decorate(layer, spv::Decoration::Flat);
    }
    if (loads.AnyComponent(IR::Attribute::PositionX)) {
        const bool is_fragment{stage == Stage::Fragment};
        if (!is_fragment && profile.has_broken_spirv_position_input) {
            need_input_position_indirect = true;

            const Id input_position_struct = TypeStruct(F32[4]);
            input_position = DefineInput(*this, input_position_struct, true);

            MemberDecorate(input_position_struct, 0, spv::Decoration::BuiltIn,
                           static_cast<unsigned>(spv::BuiltIn::Position));
            Decorate(input_position_struct, spv::Decoration::Block);
        } else {
            const spv::BuiltIn built_in{is_fragment ? spv::BuiltIn::FragCoord
                                                    : spv::BuiltIn::Position};
            input_position = DefineInput(*this, F32[4], true, built_in);

            if (profile.support_geometry_shader_passthrough) {
                if (info.passthrough.AnyComponent(IR::Attribute::PositionX)) {
                    Decorate(input_position, spv::Decoration::PassthroughNV);
                }
            }
        }
    }
    if (loads[IR::Attribute::InstanceId]) {
        if (profile.support_vertex_instance_id) {
            instance_id = DefineInput(*this, U32[1], true, spv::BuiltIn::InstanceId);
            if (loads[IR::Attribute::BaseInstance]) {
                base_instance = DefineInput(*this, U32[1], true, spv::BuiltIn::BaseInstance);
            }
        } else {
            instance_index = DefineInput(*this, U32[1], true, spv::BuiltIn::InstanceIndex);
            base_instance = DefineInput(*this, U32[1], true, spv::BuiltIn::BaseInstance);
        }
    } else if (loads[IR::Attribute::BaseInstance]) {
        base_instance = DefineInput(*this, U32[1], true, spv::BuiltIn::BaseInstance);
    }
    if (loads[IR::Attribute::VertexId]) {
        if (profile.support_vertex_instance_id) {
            vertex_id = DefineInput(*this, U32[1], true, spv::BuiltIn::VertexId);
            if (loads[IR::Attribute::BaseVertex]) {
                base_vertex = DefineInput(*this, U32[1], true, spv::BuiltIn::BaseVertex);
            }
        } else {
            vertex_index = DefineInput(*this, U32[1], true, spv::BuiltIn::VertexIndex);
            base_vertex = DefineInput(*this, U32[1], true, spv::BuiltIn::BaseVertex);
        }
    } else if (loads[IR::Attribute::BaseVertex]) {
        base_vertex = DefineInput(*this, U32[1], true, spv::BuiltIn::BaseVertex);
    }
    if (loads[IR::Attribute::DrawID]) {
        draw_index = DefineInput(*this, U32[1], true, spv::BuiltIn::DrawIndex);
    }
    if (loads[IR::Attribute::FrontFace]) {
        front_face = DefineInput(*this, U1, true, spv::BuiltIn::FrontFacing);
    }
    if (loads[IR::Attribute::PointSpriteS] || loads[IR::Attribute::PointSpriteT]) {
        point_coord = DefineInput(*this, F32[2], true, spv::BuiltIn::PointCoord);
    }
    if (loads[IR::Attribute::TessellationEvaluationPointU] ||
        loads[IR::Attribute::TessellationEvaluationPointV]) {
        tess_coord = DefineInput(*this, F32[3], false, spv::BuiltIn::TessCoord);
    }
    for (size_t index = 0; index < IR::NUM_GENERICS; ++index) {
        const AttributeType input_type{runtime_info.generic_input_types[index]};
        if (!runtime_info.previous_stage_stores.Generic(index)) {
            continue;
        }
        if (!loads.Generic(index)) {
            continue;
        }
        if (input_type == AttributeType::Disabled) {
            continue;
        }
        const Id type{GetAttributeType(*this, input_type)};
        const Id id{DefineInput(*this, type, true)};
        Decorate(id, spv::Decoration::Location, static_cast<u32>(index));
        Name(id, fmt::format("in_attr{}", index));
        input_generics[index] = GetAttributeInfo(*this, input_type, id);

        if (info.passthrough.Generic(index) && profile.support_geometry_shader_passthrough) {
            Decorate(id, spv::Decoration::PassthroughNV);
        }
        if (stage != Stage::Fragment) {
            continue;
        }
        const bool is_integer = input_type == AttributeType::SignedInt ||
                                input_type == AttributeType::UnsignedInt;
        if (runtime_info.per_primitive_generics.test(index)) {
            // Written per primitive by a mesh program: constant over the primitive.
            AddExtension("SPV_EXT_mesh_shader");
            AddCapability(spv::Capability::MeshShadingEXT);
            Decorate(id, spv::Decoration::PerPrimitiveEXT);
            if (is_integer) {
                Decorate(id, spv::Decoration::Flat);
            }
            continue;
        }
        if (is_integer) {
            Decorate(id, spv::Decoration::Flat);
        } else {
            switch (info.interpolation[index]) {
            case Interpolation::Smooth:
                break;
            case Interpolation::NoPerspective:
                Decorate(id, spv::Decoration::NoPerspective);
                break;
            case Interpolation::Flat:
                Decorate(id, spv::Decoration::Flat);
                break;
            }
        }
    }
    if (stage == Stage::TessellationEval) {
        if (info.loads_tess_level_outer) {
            const Id type{TypeArray(F32[1], Const(4U))};
            input_tess_level_outer = DefineInput(*this, type, false, spv::BuiltIn::TessLevelOuter);
            Decorate(input_tess_level_outer, spv::Decoration::Patch);
        }
        if (info.loads_tess_level_inner) {
            const Id type{TypeArray(F32[1], Const(2U))};
            input_tess_level_inner = DefineInput(*this, type, false, spv::BuiltIn::TessLevelInner);
            Decorate(input_tess_level_inner, spv::Decoration::Patch);
        }
        for (size_t index = 0; index < info.uses_patches.size(); ++index) {
            if (!info.uses_patches[index]) {
                continue;
            }
            const Id id{DefineInput(*this, F32[4], false)};
            Decorate(id, spv::Decoration::Patch);
            Decorate(id, spv::Decoration::Location, static_cast<u32>(index));
            patches[index] = id;
        }
    }
}

void EmitContext::DefineMesh(const IR::Program& program) {
    if (stage != Stage::Task && stage != Stage::Mesh) {
        return;
    }
    AddExtension("SPV_EXT_mesh_shader");
    AddCapability(spv::Capability::MeshShadingEXT);
    mesh_info = program.mesh;
    mesh_threads = program.workgroup_size[0];
    // Reject malformed shader dimensions before creating SPIR-V zero-length
    // arrays or reaching MeshEpilogue's per-invocation loops.
    if (mesh_threads == 0 || (stage == Stage::Task && mesh_info.payload_words < 2) ||
        (stage == Stage::Mesh &&
         (mesh_info.max_vertices == 0 || mesh_info.max_primitives == 0))) {
        throw NotImplementedException("Invalid native Task/Mesh shader dimensions");
    }
    // A Mesh-only pipeline may not carry a Task payload. The SPIR-V backing
    // array must still have non-zero length, while guest payload reads remain
    // bounded against mesh_info.payload_words rather than this allocation.
    const Id payload_type{
        TypeArray(U32[1], Const((std::max)(mesh_info.payload_words, 1U)))};
    mesh_payload = DefineVariable(*this, payload_type, std::nullopt,
                                  spv::StorageClass::TaskPayloadWorkgroupEXT);
    Name(mesh_payload, "task_payload");
    mesh_payload_u32 = TypePointer(spv::StorageClass::TaskPayloadWorkgroupEXT, U32[1]);
    if (stage == Stage::Task) {
        return;
    }
    // Output attribute region: groups of 32 vertices, then groups of 32 primitives, one 32-word
    // line per attribute. The map region keeps one map byte per word.
    const u32 vertex_lines{static_cast<u32>(mesh_info.vertex_lines.size())};
    const u32 primitive_lines{static_cast<u32>(mesh_info.primitive_lines.size())};
    // These sizes depend on guest-supplied mesh limits. Compute using u64,
    // rejecting overflow instead of wrapping a GPU Workgroup array length
    // or putting primitive lines on top of vertex output memory.
    const u64 vertex_groups{(u64{mesh_info.max_vertices} + 31U) / 32U};
    const u64 primitive_groups{(u64{mesh_info.max_primitives} + 31U) / 32U};
    const u64 vertex_words{vertex_groups * vertex_lines * 32U};
    const u64 primitive_words{primitive_groups * primitive_lines * 32U};
    const u64 attribute_words{vertex_words + primitive_words};
    const u32 primitive_vertices{mesh_info.PrimitiveVertices()};
    if (primitive_vertices == 0) {
        throw NotImplementedException("Unsupported native Mesh topology {}", mesh_info.topology);
    }
    const u64 map_bytes{4U + primitive_vertices * u64{mesh_info.max_primitives}};
    if (vertex_words > UINT32_MAX || attribute_words > UINT32_MAX ||
        map_bytes > UINT32_MAX) {
        throw NotImplementedException("Native Mesh output region exceeds u32 indexing");
    }
    mesh_primitive_base = static_cast<u32>(vertex_words);
    mesh_attribute_words = static_cast<u32>((std::max)(attribute_words, u64{1}));
    mesh_map_bytes = static_cast<u32>(map_bytes);
    mesh_shared_u32 = TypePointer(spv::StorageClass::Workgroup, U32[1]);
    mesh_attributes = DefineVariable(*this, TypeArray(U32[1], Const(mesh_attribute_words)),
                                     std::nullopt, spv::StorageClass::Workgroup);
    Name(mesh_attributes, "isbe_attributes");
    mesh_map = DefineVariable(*this, TypeArray(U32[1], Const(mesh_map_bytes)), std::nullopt,
                              spv::StorageClass::Workgroup);
    Name(mesh_map, "isbe_map");
    mesh_primitive_count =
        DefineVariable(*this, U32[1], std::nullopt, spv::StorageClass::Workgroup);
    Name(mesh_primitive_count, "isbe_primitive_count");

    const Id vertex_count{Const(mesh_info.max_vertices)};
    const Id primitive_count{Const(mesh_info.max_primitives)};
    mesh_primitive_indices = DefineVariable(
        *this, TypeArray(U32[primitive_vertices], primitive_count),
        primitive_vertices == 1   ? spv::BuiltIn::PrimitivePointIndicesEXT
        : primitive_vertices == 2 ? spv::BuiltIn::PrimitiveLineIndicesEXT
                                  : spv::BuiltIn::PrimitiveTriangleIndicesEXT,
        spv::StorageClass::Output);
    mesh_cull_primitive =
        DefineVariable(*this, TypeArray(U1, primitive_count), spv::BuiltIn::CullPrimitiveEXT,
                       spv::StorageClass::Output);
    Decorate(mesh_cull_primitive, spv::Decoration::PerPrimitiveEXT);
    std::array<Id, IR::NUM_GENERICS> generics[2]{};
    Id& point_size{mesh_point_size};
    Id primitive_layer{}, primitive_viewport{}, primitive_id_output{};
    if (primitive_vertices == 1) {
        point_size = DefineVariable(*this, TypeArray(F32[1], vertex_count),
                                    spv::BuiltIn::PointSize, spv::StorageClass::Output);
    }
    const auto per_primitive_builtin = [&](Id& variable, spv::BuiltIn builtin) {
        if (!Sirit::ValidId(variable)) {
            variable = DefineVariable(*this, TypeArray(U32[1], primitive_count), builtin,
                                      spv::StorageClass::Output);
            Decorate(variable, spv::Decoration::PerPrimitiveEXT);
        }
        return MeshLineTarget{variable, ~0U, false};
    };
    const auto target = [&](u32 line, bool per_primitive) -> MeshLineTarget {
        const IR::Attribute attribute{line};
        if (IR::IsGeneric(attribute)) {
            const u32 index{IR::GenericAttributeIndex(attribute)};
            Id& variable{generics[per_primitive][index]};
            if (!Sirit::ValidId(variable)) {
                variable = DefineVariable(
                    *this, TypeArray(F32[4], per_primitive ? primitive_count : vertex_count),
                    std::nullopt, spv::StorageClass::Output);
                Decorate(variable, spv::Decoration::Location, index);
                if (per_primitive) {
                    Decorate(variable, spv::Decoration::PerPrimitiveEXT);
                }
            }
            return {variable, IR::GenericAttributeElement(attribute), true};
        }
        if (per_primitive) {
            switch (attribute) {
            case IR::Attribute::PrimitiveId:
                return per_primitive_builtin(primitive_id_output, spv::BuiltIn::PrimitiveId);
            case IR::Attribute::Layer:
                return per_primitive_builtin(primitive_layer, spv::BuiltIn::Layer);
            case IR::Attribute::ViewportIndex:
                return per_primitive_builtin(primitive_viewport, spv::BuiltIn::ViewportIndex);
            default:
                return {};
            }
        }
        switch (attribute) {
        case IR::Attribute::PositionX:
        case IR::Attribute::PositionY:
        case IR::Attribute::PositionZ:
        case IR::Attribute::PositionW:
            if (!Sirit::ValidId(output_position)) {
                output_position = DefineVariable(*this, TypeArray(F32[4], vertex_count),
                                                 spv::BuiltIn::Position, spv::StorageClass::Output);
            }
            return {output_position,
                    static_cast<u32>(attribute) - static_cast<u32>(IR::Attribute::PositionX), true};
        case IR::Attribute::PointSize:
            if (!Sirit::ValidId(point_size)) {
                point_size = DefineVariable(*this, TypeArray(F32[1], vertex_count),
                                            spv::BuiltIn::PointSize, spv::StorageClass::Output);
            }
            return {point_size, ~0U, true};
        default:
            return {}; // per-primitive values in vertex lines have no vertex output
        }
    };
    for (const u32 line : mesh_info.vertex_lines) {
        mesh_vertex_targets.push_back(target(line, false));
    }
    for (const u32 line : mesh_info.primitive_lines) {
        mesh_primitive_targets.push_back(target(line, true));
    }
}

void EmitContext::DefineOutputs(const IR::Program& program) {
    const Info& info{program.info};
    // SPIR-V TransformFeedback/Xfb is only legal on the final
    // vertex-producing graphics stages. Never advertise Xfb on Compute,
    // Fragment, Task, Mesh or TessellationControl programs; otherwise a
    // native shader can pass source checks but fail Vulkan module validation.
    if (runtime_info.xfb_count != 0 &&
        stage != Stage::VertexA && stage != Stage::VertexB &&
        stage != Stage::TessellationEval && stage != Stage::Geometry) {
        throw NotImplementedException("Transform feedback on unsupported shader stage");
    }
    if (stage == Stage::Task || stage == Stage::Mesh) {
        return; // DefineMesh
    }
    const std::optional<u32> invocations{program.invocations};
    if (runtime_info.convert_depth_mode || info.stores.AnyComponent(IR::Attribute::PositionX) ||
        stage == Stage::VertexB) {
        output_position = DefineOutput(*this, F32[4], invocations, spv::BuiltIn::Position);
    }
    if (info.stores[IR::Attribute::PointSize] || runtime_info.fixed_state_point_size) {
        if (stage == Stage::Fragment) {
            throw NotImplementedException("Storing PointSize in fragment stage");
        }
        output_point_size = DefineOutput(*this, F32[1], invocations, spv::BuiltIn::PointSize);
    }
    if (info.stores.ClipDistances()) {
        if (stage == Stage::Fragment) {
            throw NotImplementedException("Storing ClipDistance in fragment stage");
        }
        if (profile.max_user_clip_distances > 0) {
            const u32 used{(std::min)(profile.max_user_clip_distances, 8u)};
            const std::array<Id, 8> zero{f32_zero_value, f32_zero_value, f32_zero_value,
                                         f32_zero_value, f32_zero_value, f32_zero_value,
                                         f32_zero_value, f32_zero_value};
            const Id type{TypeArray(F32[1], Const(used))};
            const Id initializer{ConstantComposite(type, std::span(zero).subspan(0, used))};
            clip_distances =
                DefineOutput(*this, type, invocations, spv::BuiltIn::ClipDistance, initializer);
        }
    }
    if (info.stores[IR::Attribute::Layer] &&
        (profile.support_viewport_index_layer_non_geometry || stage == Stage::Geometry)) {
        if (stage == Stage::Fragment) {
            throw NotImplementedException("Storing Layer in fragment stage");
        }
        layer = DefineOutput(*this, U32[1], invocations, spv::BuiltIn::Layer);
    }
    if (info.stores[IR::Attribute::ViewportIndex] &&
        (profile.support_viewport_index_layer_non_geometry || stage == Stage::Geometry)) {
        if (stage == Stage::Fragment) {
            throw NotImplementedException("Storing ViewportIndex in fragment stage");
        }
        viewport_index = DefineOutput(*this, U32[1], invocations, spv::BuiltIn::ViewportIndex);
    }
    if (info.stores[IR::Attribute::ViewportMask] && profile.support_viewport_mask) {
        viewport_mask = DefineOutput(*this, TypeArray(U32[1], Const(1u)), std::nullopt,
                                     spv::BuiltIn::ViewportMaskNV);
    }
    for (size_t index = 0; index < IR::NUM_GENERICS; ++index) {
        if (info.stores.Generic(index)) {
            DefineGenericOutput(*this, index, invocations);
        }
    }
    switch (stage) {
    case Stage::TessellationControl:
        if (info.stores_tess_level_outer || info.loads_tess_level_outer) {
            const Id type{TypeArray(F32[1], Const(4U))};
            output_tess_level_outer =
                DefineOutput(*this, type, std::nullopt, spv::BuiltIn::TessLevelOuter);
            Decorate(output_tess_level_outer, spv::Decoration::Patch);
        }
        if (info.stores_tess_level_inner || info.loads_tess_level_inner) {
            const Id type{TypeArray(F32[1], Const(2U))};
            output_tess_level_inner =
                DefineOutput(*this, type, std::nullopt, spv::BuiltIn::TessLevelInner);
            Decorate(output_tess_level_inner, spv::Decoration::Patch);
        }
        for (size_t index = 0; index < info.uses_patches.size(); ++index) {
            if (!info.uses_patches[index]) {
                continue;
            }
            const Id id{DefineOutput(*this, F32[4], std::nullopt)};
            Decorate(id, spv::Decoration::Patch);
            Decorate(id, spv::Decoration::Location, static_cast<u32>(index));
            patches[index] = id;
        }
        break;
    case Stage::Fragment:
        for (u32 index = 0; index < 8; ++index) {
            const bool need_dual_source = runtime_info.dual_source_blend && index <= 1;
            if (!need_dual_source && !info.stores_frag_color[index] &&
                !profile.need_declared_frag_colors) {
                continue;
            }
            const Id type{GetAttributeType(*this, runtime_info.color_output_types[index])};
            frag_color[index] = DefineOutput(*this, type, std::nullopt);
            // Correct mapping for dual-source blending
            if (runtime_info.dual_source_blend && index <= 1) {
                Decorate(frag_color[index], spv::Decoration::Location, 0u);
                Decorate(frag_color[index], spv::Decoration::Index, index);
                Name(frag_color[index], index == 0 ? "frag_color0" : "frag_color0_secondary");
            } else {
                Decorate(frag_color[index], spv::Decoration::Location, index);
                Name(frag_color[index], fmt::format("frag_color{}", index));
            }
        }
        if (info.stores_frag_depth) {
            frag_depth = DefineOutput(*this, F32[1], std::nullopt);
            Decorate(frag_depth, spv::Decoration::BuiltIn, spv::BuiltIn::FragDepth);
        }
        if (info.stores_sample_mask) {
            const Id array_type{TypeArray(U32[1], Const(1U))};
            sample_mask = DefineOutput(*this, array_type, std::nullopt);
            Decorate(sample_mask, spv::Decoration::BuiltIn, spv::BuiltIn::SampleMask);
        }
        break;
    default:
        break;
    }
}

} // namespace Shader::Backend::SPIRV
