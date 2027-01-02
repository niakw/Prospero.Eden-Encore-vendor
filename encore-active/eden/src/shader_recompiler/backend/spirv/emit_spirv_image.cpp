// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <boost/container/static_vector.hpp>

#include "common/settings.h"
#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/backend/spirv/emit_spirv_instructions.h"
#include "shader_recompiler/backend/spirv/spirv_emit_context.h"
#include "shader_recompiler/frontend/ir/modifiers.h"
#include "shader_recompiler/frontend/ampere/native_indirect_cbuf.h"
#include <algorithm>
#include <limits>
#include <optional>

namespace Shader::Backend::SPIRV {
namespace {

enum class NonUniformKind {
    SampledImage,
    StorageImage,
    UniformTexelBuffer,
    StorageTexelBuffer,
};

[[nodiscard]] bool IsNonUniformSupported(const Profile& profile, NonUniformKind kind) noexcept {
    switch (kind) {
    case NonUniformKind::SampledImage:
        return profile.support_sampled_image_array_nonuniform_indexing;
    case NonUniformKind::StorageImage:
        return profile.support_storage_image_array_nonuniform_indexing;
    case NonUniformKind::UniformTexelBuffer:
        return profile.support_uniform_texel_buffer_array_nonuniform_indexing;
    case NonUniformKind::StorageTexelBuffer:
        return profile.support_storage_texel_buffer_array_nonuniform_indexing;
    }
    return false;
}

void DecorateNonUniform(EmitContext& ctx, Id object) {
    if (ctx.non_uniform_ids.contains(object.value)) {
        return;
    }
    ctx.Decorate(object, spv::Decoration::NonUniform);
    ctx.non_uniform_ids.insert(object.value);
}

[[nodiscard]] bool IsProvablyDynamicallyUniform(const IR::Value& value, int depth = 0) {
    if (value.IsImmediate()) {
        return true;
    }
    if (depth >= 8) {
        return false;
    }
    const IR::Inst* const inst = value.TryInstRecursive();
    if (!inst) {
        return false;
    }
    switch (inst->GetOpcode()) {
    case IR::Opcode::GetCbufU32:
    case IR::Opcode::GetCbufU32x2:
    case IR::Opcode::IAdd32:
    case IR::Opcode::ISub32:
    case IR::Opcode::IMul32:
    case IR::Opcode::ShiftLeftLogical32:
    case IR::Opcode::ShiftRightLogical32:
    case IR::Opcode::ShiftRightArithmetic32:
    case IR::Opcode::BitwiseAnd32:
    case IR::Opcode::BitwiseOr32:
    case IR::Opcode::BitwiseXor32:
    case IR::Opcode::BitFieldUExtract:
    case IR::Opcode::BitFieldSExtract:
    case IR::Opcode::BitFieldInsert:
    case IR::Opcode::UMin32:
    case IR::Opcode::UMax32:
    case IR::Opcode::SMin32:
    case IR::Opcode::SMax32:
    case IR::Opcode::CompositeExtractU32x2:
    case IR::Opcode::CompositeExtractU32x3:
    case IR::Opcode::CompositeExtractU32x4: {
        const size_t n = inst->NumArgs();
        for (size_t i = 0; i < n; ++i) {
            if (!IsProvablyDynamicallyUniform(inst->Arg(i), depth + 1)) {
                return false;
            }
        }
        return true;
    }
    default:
        return false;
    }
}

[[nodiscard]] bool MarkNonUniform(EmitContext& ctx, Id idx, const IR::Value& index,
                                  NonUniformKind kind) {
    const bool uniform_index = (kind == NonUniformKind::UniformTexelBuffer ||
                                kind == NonUniformKind::StorageTexelBuffer)
                                   ? index.IsImmediate()
                                   : IsProvablyDynamicallyUniform(index);
    if (uniform_index) {
        return false;
    }
    // Never emit an undecorated OpAccessChain when the selected Vulkan
    // device lacks this descriptor class's non-uniform indexing feature:
    // the driver could then sample another guest texture silently.
    if (!IsNonUniformSupported(ctx.profile, kind)) {
        throw LogicError("Native dynamic image descriptor requires non-uniform indexing support");
    }
    DecorateNonUniform(ctx, idx);
    switch (kind) {
    case NonUniformKind::SampledImage:
        ctx.uses_nonuniform_sampled_image = true;
        break;
    case NonUniformKind::StorageImage:
        ctx.uses_nonuniform_storage_image = true;
        break;
    case NonUniformKind::UniformTexelBuffer:
        ctx.uses_nonuniform_uniform_texel_buffer = true;
        break;
    case NonUniformKind::StorageTexelBuffer:
        ctx.uses_nonuniform_storage_texel_buffer = true;
        break;
    }
    return true;
}

class ImageOperands {
public:
    [[maybe_unused]] static constexpr bool ImageSampleOffsetAllowed = false;
    [[maybe_unused]] static constexpr bool ImageGatherOffsetAllowed = true;
    [[maybe_unused]] static constexpr bool ImageFetchOffsetAllowed = false;
    [[maybe_unused]] static constexpr bool ImageGradientOffsetAllowed = false;

    explicit ImageOperands(EmitContext& ctx, bool has_bias, bool has_lod, bool has_lod_clamp,
                           Id lod, const IR::Value& offset) {
        if (has_bias) {
            const Id bias{has_lod_clamp ? ctx.OpCompositeExtract(ctx.F32[1], lod, 0) : lod};
            Add(spv::ImageOperandsMask::Bias, bias);
        }
        if (has_lod) {
            const Id lod_value{has_lod_clamp ? ctx.OpCompositeExtract(ctx.F32[1], lod, 0) : lod};
            Add(spv::ImageOperandsMask::Lod, lod_value);
        }
        AddOffset(ctx, offset, ImageSampleOffsetAllowed);
        if (has_lod_clamp) {
            ctx.AddCapability(spv::Capability::MinLod);
            const Id lod_clamp{has_bias ? ctx.OpCompositeExtract(ctx.F32[1], lod, 1) : lod};
            Add(spv::ImageOperandsMask::MinLod, lod_clamp);
        }
    }

    explicit ImageOperands(EmitContext& ctx, const IR::Value& offset, const IR::Value& offset2) {
        if (offset2.IsEmpty()) {
            AddOffset(ctx, offset, ImageGatherOffsetAllowed);
            return;
        }
        const std::array values{offset.InstRecursive(), offset2.InstRecursive()};
        if (!values[0]->AreAllArgsImmediates() || !values[1]->AreAllArgsImmediates()) {
            LOG_WARNING(Shader_SPIRV, "Not all arguments in PTP are immediate, ignoring");
            return;
        }
        const IR::Opcode opcode{values[0]->GetOpcode()};
        if (opcode != values[1]->GetOpcode() || opcode != IR::Opcode::CompositeConstructU32x4) {
            throw LogicError("Invalid PTP arguments");
        }
        auto read{[&](unsigned int a, unsigned int b) { return static_cast<s32>(values[a]->Arg(b).U32()); }};

        const Id offsets{ctx.ConstantComposite(
            ctx.TypeArray(ctx.S32[2], ctx.Const(4U)), ctx.SConst(read(0, 0), read(0, 1)),
            ctx.SConst(read(0, 2), read(0, 3)), ctx.SConst(read(1, 0), read(1, 1)),
            ctx.SConst(read(1, 2), read(1, 3)))};
        Add(spv::ImageOperandsMask::ConstOffsets, offsets);
    }

    explicit ImageOperands(Id lod, Id ms) {
        if (Sirit::ValidId(lod)) {
            Add(spv::ImageOperandsMask::Lod, lod);
        }
        if (Sirit::ValidId(ms)) {
            Add(spv::ImageOperandsMask::Sample, ms);
        }
    }

    explicit ImageOperands(EmitContext& ctx, bool has_lod_clamp, Id derivatives,
                           u32 num_derivatives, const IR::Value& offset, Id lod_clamp) {
        if (!Sirit::ValidId(derivatives)) {
            throw LogicError("Derivatives must be present");
        }
        boost::container::static_vector<Id, 3> deriv_x_accum;
        boost::container::static_vector<Id, 3> deriv_y_accum;
        for (u32 i = 0; i < num_derivatives; ++i) {
            deriv_x_accum.push_back(ctx.OpCompositeExtract(ctx.F32[1], derivatives, i * 2));
            deriv_y_accum.push_back(ctx.OpCompositeExtract(ctx.F32[1], derivatives, i * 2 + 1));
        }
        if (num_derivatives == 1) {
            // A 1D image takes scalar derivatives; F32[1] is the scalar type, which can't be the
            // result of a composite construct.
            Add(spv::ImageOperandsMask::Grad, deriv_x_accum[0], deriv_y_accum[0]);
        } else {
            const Id derivatives_X{ctx.OpCompositeConstruct(
                ctx.F32[num_derivatives], std::span{deriv_x_accum.data(), deriv_x_accum.size()})};
            const Id derivatives_Y{ctx.OpCompositeConstruct(
                ctx.F32[num_derivatives], std::span{deriv_y_accum.data(), deriv_y_accum.size()})};
            Add(spv::ImageOperandsMask::Grad, derivatives_X, derivatives_Y);
        }
        AddOffset(ctx, offset, ImageGradientOffsetAllowed);
        if (has_lod_clamp) {
            ctx.AddCapability(spv::Capability::MinLod);
            Add(spv::ImageOperandsMask::MinLod, lod_clamp);
        }
    }

    explicit ImageOperands(EmitContext& ctx, bool has_lod_clamp, Id derivatives_1, Id derivatives_2,
                           const IR::Value& offset, Id lod_clamp) {
        if (!Sirit::ValidId(derivatives_1) || !Sirit::ValidId(derivatives_2)) {
            throw LogicError("Derivatives must be present");
        }
        boost::container::static_vector<Id, 3> deriv_1_accum{
            ctx.OpCompositeExtract(ctx.F32[1], derivatives_1, 0),
            ctx.OpCompositeExtract(ctx.F32[1], derivatives_1, 2),
            ctx.OpCompositeExtract(ctx.F32[1], derivatives_2, 0),
        };
        boost::container::static_vector<Id, 3> deriv_2_accum{
            ctx.OpCompositeExtract(ctx.F32[1], derivatives_1, 1),
            ctx.OpCompositeExtract(ctx.F32[1], derivatives_1, 3),
            ctx.OpCompositeExtract(ctx.F32[1], derivatives_2, 1),
        };
        const Id derivatives_id1{ctx.OpCompositeConstruct(
            ctx.F32[3], std::span{deriv_1_accum.data(), deriv_1_accum.size()})};
        const Id derivatives_id2{ctx.OpCompositeConstruct(
            ctx.F32[3], std::span{deriv_2_accum.data(), deriv_2_accum.size()})};
        Add(spv::ImageOperandsMask::Grad, derivatives_id1, derivatives_id2);
        AddOffset(ctx, offset, ImageGradientOffsetAllowed);
        if (has_lod_clamp) {
            ctx.AddCapability(spv::Capability::MinLod);
            Add(spv::ImageOperandsMask::MinLod, lod_clamp);
        }
    }

    std::span<const Id> Span() const noexcept {
        return std::span{operands.data(), operands.size()};
    }

    std::optional<spv::ImageOperandsMask> MaskOptional() const noexcept {
        return mask != spv::ImageOperandsMask{} ? std::make_optional(mask) : std::nullopt;
    }

    spv::ImageOperandsMask Mask() const noexcept {
        return mask;
    }

private:
    void AddOffset(EmitContext& ctx, const IR::Value& offset, bool runtime_offset_allowed) {
        if (offset.IsEmpty()) {
            return;
        }
        if (offset.IsImmediate()) {
            Add(spv::ImageOperandsMask::ConstOffset, ctx.SConst(static_cast<s32>(offset.U32())));
            return;
        }
        IR::Inst* const inst{offset.InstRecursive()};
        if (inst->AreAllArgsImmediates()) {
            switch (inst->GetOpcode()) {
            case IR::Opcode::CompositeConstructU32x2:
                Add(spv::ImageOperandsMask::ConstOffset,
                    ctx.SConst(static_cast<s32>(inst->Arg(0).U32()),
                               static_cast<s32>(inst->Arg(1).U32())));
                return;
            case IR::Opcode::CompositeConstructU32x3:
                Add(spv::ImageOperandsMask::ConstOffset,
                    ctx.SConst(static_cast<s32>(inst->Arg(0).U32()),
                               static_cast<s32>(inst->Arg(1).U32()),
                               static_cast<s32>(inst->Arg(2).U32())));
                return;
            case IR::Opcode::CompositeConstructU32x4:
                Add(spv::ImageOperandsMask::ConstOffset,
                    ctx.SConst(static_cast<s32>(inst->Arg(0).U32()),
                               static_cast<s32>(inst->Arg(1).U32()),
                               static_cast<s32>(inst->Arg(2).U32()),
                               static_cast<s32>(inst->Arg(3).U32())));
                return;
            default:
                break;
            }
        }
        if (runtime_offset_allowed) {
            Add(spv::ImageOperandsMask::Offset, ctx.Def(offset));
        }
    }

    void Add(spv::ImageOperandsMask new_mask, Id value) {
        mask = static_cast<spv::ImageOperandsMask>(static_cast<unsigned>(mask) |
                                                   static_cast<unsigned>(new_mask));
        operands.push_back(value);
    }

    void Add(spv::ImageOperandsMask new_mask, Id value_1, Id value_2) {
        mask = static_cast<spv::ImageOperandsMask>(static_cast<unsigned>(mask) |
                                                   static_cast<unsigned>(new_mask));
        operands.push_back(value_1);
        operands.push_back(value_2);
    }

    boost::container::static_vector<Id, 4> operands;
    spv::ImageOperandsMask mask{};
};

[[nodiscard]] bool IsDynamicImageOffset(const IR::Value& offset) {
    if (offset.IsEmpty() || offset.IsImmediate()) {
        return false;
    }
    IR::Inst* const inst{offset.InstRecursive()};
    if (inst->AreAllArgsImmediates()) {
        switch (inst->GetOpcode()) {
        case IR::Opcode::CompositeConstructU32x2:
        case IR::Opcode::CompositeConstructU32x3:
        case IR::Opcode::CompositeConstructU32x4:
            return false;
        default:
            break;
        }
    }
    return true;
}

// For a statically selected descriptor, rejecting a foreign index is
// mandatory: OpAccessChain on an out-of-range OpTypeArray element is
// undefined and can sample or write another guest resource. Dynamic
// indices retain the normal native descriptor path pending a separate
// runtime-bounds proof; never silently clamp an invalid guest index.
// A one-element descriptor is not an index-free descriptor. A constant
// foreign guest index must be rejected even when an OpTypeArray is optimized
// away. Dynamic indices still require separate shader-side bounds control.
void CheckSingletonTextureIndex(const IR::Value& index, u32 count) {
    // A missing descriptor has no valid singleton to load. The array
    // branch rejects count==0 already; keep the zero-element case equally
    // fail-closed for sampled, texel and storage images.
    if (count != 1)
        throw LogicError("Invalid singleton texture descriptor count");
    if (index.IsEmpty()) return;
    if (index.Type() != IR::Type::U32)
        throw LogicError("Invalid singleton texture descriptor index type");
    // A singleton has only element zero. For a runtime-variable index
    // the current emitter would ignore it and always bind element zero,
    // fabricating a valid texture for an invalid guest index. Reject this
    // unsupported form instead; dynamic arrays with count>1 still emit
    // their real OpAccessChain and are validated independently on Vulkan.
    if (!index.IsImmediate())
        throw LogicError("Dynamic singleton texture descriptor index unsupported");
    if (index.U32() != 0)
        throw LogicError("Singleton texture descriptor index out of range");
}

// Native Ampere descriptor arrays must never index outside their reflected
// Vulkan binding. The ordinary Maxwell/NS1 emitter keeps its exact behavior.
// No SPIR-V runtime bounds trap exists for a dynamic image OpAccessChain:
// admit only the actual IR expressions with a provable inclusive U32 maximum.
// This is conservative: unsupported unknown register/SSBO indexes are
// rejected before publication, not wrapped to texture zero.
[[nodiscard]] std::optional<u32> NativeBoundedImageIndexMaximum(
    const IR::Value& raw, unsigned depth = 0) {
    if (depth >= 8) return std::nullopt;
    const auto value = raw.Resolve();
    if (value.IsEmpty() || value.Type() != IR::Type::U32) return std::nullopt;
    if (value.IsImmediate()) return value.U32();
    const auto* const inst = value.TryInstRecursive();
    if (!inst) return std::nullopt;
    const auto opcode = inst->GetOpcode();
    const auto a = inst->Arg(0).Resolve();
    const auto b = inst->Arg(1).Resolve();
    if (opcode == IR::Opcode::BitwiseAnd32 ||
        opcode == IR::Opcode::UMin32) {
        // (arbitrary U32 & literal_mask) <= mask;
        // min(arbitrary U32,literal_ceiling) <= ceiling.
        if (a.IsImmediate() && a.Type() == IR::Type::U32)
            return a.U32();
        if (b.IsImmediate() && b.Type() == IR::Type::U32)
            return b.U32();
        return std::nullopt;
    }
    if (opcode == IR::Opcode::BitFieldUExtract) {
        const auto bit_offset = inst->Arg(1).Resolve();
        const auto bit_count = inst->Arg(2).Resolve();
        if (!bit_offset.IsImmediate() || !bit_count.IsImmediate() ||
            bit_offset.Type() != IR::Type::U32 ||
            bit_count.Type() != IR::Type::U32)
            return std::nullopt;
        const u32 first = bit_offset.U32();
        const u32 bits = bit_count.U32();
        if (first >= 32 || !bits || bits > 32 - first)
            return std::nullopt;
        return bits == 32 ? std::numeric_limits<u32>::max()
                          : (u32{1} << bits) - 1;
    }
    if (opcode == IR::Opcode::ShiftRightLogical32) {
        if (!b.IsImmediate() || b.Type() != IR::Type::U32 || b.U32() >= 32)
            return std::nullopt;
        // An unknown U32 shifted right by N is at most 0xffffffff >> N.
        const auto prior = NativeBoundedImageIndexMaximum(a, depth + 1);
        const u32 bound = prior.value_or(std::numeric_limits<u32>::max());
        return bound >> b.U32();
    }
    if (opcode == IR::Opcode::SelectU32) {
        const auto yes = NativeBoundedImageIndexMaximum(inst->Arg(1), depth + 1);
        const auto no = NativeBoundedImageIndexMaximum(inst->Arg(2), depth + 1);
        if (!yes || !no) return std::nullopt;
        return std::max(*yes, *no);
    }
    if (opcode == IR::Opcode::IAdd32) {
        // An add is bounded only if BOTH operands are proven and no 32-bit
        // overflow can wrap a guest index into a fabricated valid binding.
        const auto lhs = NativeBoundedImageIndexMaximum(a, depth + 1);
        const auto rhs = NativeBoundedImageIndexMaximum(b, depth + 1);
        if (!lhs || !rhs || *rhs > std::numeric_limits<u32>::max() - *lhs)
            return std::nullopt;
        return *lhs + *rhs;
    }
    return std::nullopt;
}

[[nodiscard]] Id CheckedTextureArrayIndex(EmitContext& ctx,
                                          const IR::Value& index, u32 count) {
    if (!count || index.IsEmpty() || index.Type() != IR::Type::U32)
        throw LogicError("Invalid image descriptor index type");
    if (index.IsImmediate()) {
        const u32 selected = index.U32();
        if (selected >= count)
            throw LogicError("Image descriptor array index out of range");
        return ctx.Const(selected);
    }
    if (Shader::Ampere::NativeSpirvCbufBoundsActive()) {
        // Only a proven range may reach native QMD3 Vulkan. The scope is
        // thread-local and managed by the real native compiler; no Maxwell
        // image lookup is modified.
        const auto maximum = NativeBoundedImageIndexMaximum(index);
        if (!maximum || *maximum >= count)
            throw LogicError("Native dynamic image descriptor index unbounded");
    }
    return ctx.Def(index);
}

// SPIR-V descriptor lookups must fail through the shader compiler's
// controlled LogicError path, not an uncaught std::out_of_range from at().
// In-range reflected definitions are returned unchanged; a missing binding
// is never substituted with an unrelated guest texture.
template <typename Definitions>
[[nodiscard]] decltype(auto) CheckedImageDescriptor(const Definitions& definitions,
                                                    u32 index) {
    if (index >= definitions.size()) {
        throw LogicError("Missing reflected image/texture descriptor");
    }
    return definitions[index];
}

Id Texture(EmitContext& ctx, IR::TextureInstInfo info, [[maybe_unused]] const IR::Value& index) {
    const TextureDefinition& def{CheckedImageDescriptor(ctx.textures, info.descriptor_index)};
    if (def.count > 1) {
        auto const idx = CheckedTextureArrayIndex(ctx, index, def.count);
        const bool non_uniform{MarkNonUniform(ctx, idx, index, NonUniformKind::SampledImage)};
        const Id pointer{ctx.OpAccessChain(def.pointer_type, def.id, idx)};
        const Id object{ctx.OpLoad(def.sampled_type, pointer)};
        if (non_uniform) {
            DecorateNonUniform(ctx, pointer);
            DecorateNonUniform(ctx, object);
        }
        return object;
    } else {
        CheckSingletonTextureIndex(index, def.count);
        return ctx.OpLoad(def.sampled_type, def.id);
    }
}

Id TextureImage(EmitContext& ctx, IR::TextureInstInfo info, const IR::Value& index) {
    if (info.type == TextureType::Buffer) {
        const TextureBufferDefinition& def{CheckedImageDescriptor(ctx.texture_buffers, info.descriptor_index)};
        if (def.count > 1) {
            const Id idx{CheckedTextureArrayIndex(ctx, index, def.count)};
            const bool non_uniform{
                MarkNonUniform(ctx, idx, index, NonUniformKind::UniformTexelBuffer)};
            // OpAccessChain result type is the POINTER to the selected
            // UniformConstant image, not the OpTypeImage itself.
            const Id element_ptr_type{
                ctx.TypePointer(spv::StorageClass::UniformConstant, ctx.image_buffer_type)};
            const Id ptr{ctx.OpAccessChain(element_ptr_type, def.id, idx)};
            const Id object{ctx.OpLoad(ctx.image_buffer_type, ptr)};
            if (non_uniform) {
                DecorateNonUniform(ctx, ptr);
                DecorateNonUniform(ctx, object);
            }
            return object;
        }
        CheckSingletonTextureIndex(index, def.count);
        return ctx.OpLoad(ctx.image_buffer_type, def.id);
    } else {
        const TextureDefinition& def{CheckedImageDescriptor(ctx.textures, info.descriptor_index)};
        if (def.count > 1) {
            auto const idx = CheckedTextureArrayIndex(ctx, index, def.count);
            const bool non_uniform{MarkNonUniform(ctx, idx, index, NonUniformKind::SampledImage)};
            const Id ptr = ctx.OpAccessChain(def.pointer_type, def.id, idx);
            const Id object = ctx.OpLoad(def.sampled_type, ptr);
            const Id image = ctx.OpImage(def.image_type, object);
            if (non_uniform) {
                DecorateNonUniform(ctx, ptr);
                DecorateNonUniform(ctx, object);
                DecorateNonUniform(ctx, image);
            }
            return image;
        }
        CheckSingletonTextureIndex(index, def.count);
        return ctx.OpImage(def.image_type, ctx.OpLoad(def.sampled_type, def.id));
    }
}

// A storage image or texel buffer loaded for an access, with its sampled type: a float, or a 32-bit
// integer, unsigned or signed
struct StorageImage {
    Id image;
    bool is_integer;
    bool is_signed;
};

StorageImage Image(EmitContext& ctx, const IR::Value& index, IR::TextureInstInfo info) {
    if (info.type == TextureType::Buffer) {
        const ImageBufferDefinition def{CheckedImageDescriptor(ctx.image_buffers, info.descriptor_index)};
        if (def.count > 1) {
            const Id idx{CheckedTextureArrayIndex(ctx, index, def.count)};
            const bool non_uniform{
                MarkNonUniform(ctx, idx, index, NonUniformKind::StorageTexelBuffer)};
            const Id ptr{ctx.OpAccessChain(def.pointer_type, def.id, idx)};
            const Id image{ctx.OpLoad(def.image_type, ptr)};
            if (non_uniform) {
                DecorateNonUniform(ctx, ptr);
                DecorateNonUniform(ctx, image);
            }
            return {image, def.is_integer, def.is_signed};
        }
        CheckSingletonTextureIndex(index, def.count);
        return {ctx.OpLoad(def.image_type, def.id), def.is_integer, def.is_signed};
    } else {
        const ImageDefinition def{CheckedImageDescriptor(ctx.images, info.descriptor_index)};
        if (def.count > 1) {
            const Id idx{CheckedTextureArrayIndex(ctx, index, def.count)};
            const bool non_uniform{MarkNonUniform(ctx, idx, index, NonUniformKind::StorageImage)};
            const Id ptr{ctx.OpAccessChain(def.pointer_type, def.id, idx)};
            const Id image{ctx.OpLoad(def.image_type, ptr)};
            if (non_uniform) {
                DecorateNonUniform(ctx, ptr);
                DecorateNonUniform(ctx, image);
            }
            return {image, def.is_integer, def.is_signed};
        }
        CheckSingletonTextureIndex(index, def.count);
        return {ctx.OpLoad(def.image_type, def.id), def.is_integer, def.is_signed};
    }
}

bool IsTextureMsaa(EmitContext& ctx, const IR::TextureInstInfo& info) {
    if (info.type == TextureType::Buffer) {
        return false;
    }
    return CheckedImageDescriptor(ctx.textures, info.descriptor_index).is_multisample;
}

bool IsTextureInteger(EmitContext& ctx, const IR::TextureInstInfo& info) {
    if (info.type == TextureType::Buffer) {
        return false;
    }
    return CheckedImageDescriptor(ctx.textures, info.descriptor_index).is_integer;
}

Id Decorate(EmitContext& ctx, IR::Inst* inst, Id sample) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    if (info.relaxed_precision != 0) {
        ctx.Decorate(sample, spv::Decoration::RelaxedPrecision);
    }
    return sample;
}

template <typename MethodPtrType, typename... Args>
Id Emit(MethodPtrType sparse_ptr, MethodPtrType non_sparse_ptr, EmitContext& ctx, IR::Inst* inst,
        Id result_type, Args&&... args) {
    IR::Inst* const sparse{inst->GetAssociatedPseudoOperation(IR::Opcode::GetSparseFromOp)};
    if (!sparse) {
        return Decorate(ctx, inst, (ctx.*non_sparse_ptr)(result_type, std::forward<Args>(args)...));
    }
    const Id struct_type{ctx.TypeStruct(ctx.U32[1], result_type)};
    const Id sample{(ctx.*sparse_ptr)(struct_type, std::forward<Args>(args)...)};
    const Id resident_code{ctx.OpCompositeExtract(ctx.U32[1], sample, 0U)};
    sparse->SetDefinition(ctx.OpImageSparseTexelsResident(ctx.U1, resident_code));
    sparse->Invalidate();
    Decorate(ctx, inst, sample);
    return ctx.OpCompositeExtract(result_type, sample, 1U);
}

// Sirit v1.0.5 reserves the sparse gather operands without the optional mask.
// Pass the same SPIR-V words through its counted operand span instead.
struct GatherOperands {
    std::optional<spv::ImageOperandsMask> mask;
    boost::container::static_vector<Id, 5> operands;

    std::span<const Id> Span() const noexcept {
        return {operands.data(), operands.size()};
    }
};

GatherOperands PrepareGatherOperands(IR::Inst* inst, const ImageOperands& image_operands) {
    GatherOperands result{};
    result.mask = image_operands.MaskOptional();
    if (result.mask && inst->GetAssociatedPseudoOperation(IR::Opcode::GetSparseFromOp)) {
        result.operands.push_back(Id{static_cast<u32>(*result.mask)});
        result.mask.reset();
    }
    const auto span = image_operands.Span();
    result.operands.insert(result.operands.end(), span.begin(), span.end());
    return result;
}

bool IsDynamicPtp(IR::Inst* inst, const IR::Value& offset, const IR::Value& offset2) {
    if (offset2.IsEmpty() || offset.IsEmpty() ||
        inst->GetAssociatedPseudoOperation(IR::Opcode::GetSparseFromOp)) {
        return false;
    }
    const auto constant{[](const IR::Value& value) {
        return value.IsImmediate() || value.InstRecursive()->AreAllArgsImmediates();
    }};
    return !constant(offset) || !constant(offset2);
}

// Per-tap offsets the IR could not fold to constants (ConstOffsets must be constant): one gather
// per tap with a runtime Offset, keeping the i0,j0 texel (w) of each footprint, which is the
// texel a per-tap gather returns for that tap.
template <typename GatherFn>
Id GatherDynamicPtp(EmitContext& ctx, bool is_integer, Id result_type, const IR::Value& offset,
                    const IR::Value& offset2, GatherFn&& gather) {
    const std::array packed{ctx.Def(offset), ctx.Def(offset2)};
    const Id component_type{is_integer ? ctx.U32[1] : ctx.F32[1]};
    std::array<Id, 4> texels;
    for (u32 tap = 0; tap < 4; ++tap) {
        const Id vector{packed[tap / 2]};
        const u32 first{(tap % 2) * 2};
        const Id x{ctx.OpBitcast(ctx.S32[1], ctx.OpCompositeExtract(ctx.U32[1], vector, first))};
        const Id y{ctx.OpBitcast(ctx.S32[1], ctx.OpCompositeExtract(ctx.U32[1], vector, first + 1))};
        const Id tap_offset{ctx.OpCompositeConstruct(ctx.S32[2], x, y)};
        texels[tap] = ctx.OpCompositeExtract(component_type, gather(tap_offset), 3U);
    }
    return ctx.OpCompositeConstruct(result_type, std::span<const Id>{texels.data(), texels.size()});
}

Id IsScaled(EmitContext& ctx, const IR::Value& index, Id member_index, u32 base_index) {
    const Id push_constant_u32{ctx.TypePointer(spv::StorageClass::PushConstant, ctx.U32[1])};
    Id bit{};
    if (index.IsImmediate()) {
        // Use BitwiseAnd instead of BitfieldExtract for better codegen on Nvidia OpenGL.
        // LOP32I.NZ is used to set the predicate rather than BFE+ISETP.
        const u32 index_value{index.U32() + base_index};
        const Id word_index{ctx.Const(index_value / 32)};
        const Id bit_index_mask{ctx.Const(1u << (index_value % 32))};
        const Id pointer{ctx.OpAccessChain(push_constant_u32, ctx.rescaling_push_constants,
                                           member_index, word_index)};
        const Id word{ctx.OpLoad(ctx.U32[1], pointer)};
        bit = ctx.OpBitwiseAnd(ctx.U32[1], word, bit_index_mask);
    } else {
        Id index_value{ctx.Def(index)};
        if (base_index != 0) {
            index_value = ctx.OpIAdd(ctx.U32[1], index_value, ctx.Const(base_index));
        }
        const Id word_index{ctx.OpShiftRightLogical(ctx.U32[1], index_value, ctx.Const(5u))};
        const Id bit_index{ctx.OpBitwiseAnd(ctx.U32[1], index_value, ctx.Const(31u))};
        const Id pointer{ctx.OpAccessChain(push_constant_u32, ctx.rescaling_push_constants,
                                           member_index, word_index)};
        const Id word{ctx.OpLoad(ctx.U32[1], pointer)};
        const Id bit_index_mask{ctx.OpShiftLeftLogical(ctx.U32[1], ctx.Const(1u), bit_index)};
        bit = ctx.OpBitwiseAnd(ctx.U32[1], word, bit_index_mask);
    }
    return ctx.OpINotEqual(ctx.U1, bit, ctx.u32_zero_value);
}

Id BitTest(EmitContext& ctx, Id mask, Id bit) {
    const Id shifted{ctx.OpShiftRightLogical(ctx.U32[1], mask, bit)};
    const Id bit_value{ctx.OpBitwiseAnd(ctx.U32[1], shifted, ctx.Const(1u))};
    return ctx.OpINotEqual(ctx.U1, bit_value, ctx.u32_zero_value);
}

Id ImageGatherSubpixelOffset(EmitContext& ctx, const IR::TextureInstInfo& info, Id texture,
                             Id coords) {
    // Apply a subpixel offset of 1/512 the texel size of the texture to ensure same rounding on
    // AMD hardware as on Maxwell or other Nvidia architectures.
    const auto calculate_coords{[&](size_t dim) {
        const Id nudge{ctx.Const(0x1p-9f)};
        const Id image_size{ctx.OpImageQuerySizeLod(ctx.U32[dim], texture, ctx.u32_zero_value)};
        Id offset{dim == 2 ? ctx.ConstantComposite(ctx.F32[dim], nudge, nudge)
                           : ctx.ConstantComposite(ctx.F32[dim], nudge, nudge, ctx.f32_zero_value)};
        offset = ctx.OpFDiv(ctx.F32[dim], offset, ctx.OpConvertUToF(ctx.F32[dim], image_size));
        return ctx.OpFAdd(ctx.F32[dim], coords, offset);
    }};
    switch (info.type) {
    case TextureType::Color2D:
    case TextureType::Color2DRect:
        return calculate_coords(2);
    case TextureType::ColorArray2D:
    case TextureType::ColorCube:
        return calculate_coords(3);
    default:
        return coords;
    }
}

void AddOffsetToCoordinates(EmitContext& ctx, const IR::TextureInstInfo& info, Id& coords,
                            Id offset) {
    if (!Sirit::ValidId(offset)) {
        return;
    }

    Id result_type{};
    switch (info.type) {
    case TextureType::Buffer:
    case TextureType::Color1D: {
        result_type = ctx.U32[1];
        break;
    }
    case TextureType::ColorArray1D:
        offset = ctx.OpCompositeConstruct(ctx.U32[2], offset, ctx.u32_zero_value);
        [[fallthrough]];
    case TextureType::Color2D:
    case TextureType::Color2DRect: {
        result_type = ctx.U32[2];
        break;
    }
    case TextureType::ColorArray2D:
        offset = ctx.OpCompositeConstruct(ctx.U32[3], ctx.OpCompositeExtract(ctx.U32[1], offset, 0),
                                          ctx.OpCompositeExtract(ctx.U32[1], offset, 1),
                                          ctx.u32_zero_value);
        [[fallthrough]];
    case TextureType::Color3D: {
        result_type = ctx.U32[3];
        break;
    }
    case TextureType::ColorCube:
    case TextureType::ColorArrayCube:
        return;
    }
    coords = ctx.OpIAdd(result_type, coords, offset);
}

// Dynamic AOFFI offsets cannot use SPIR-V's constant-only image offset
// operand. Apply the signed texel offset to normalized coordinates using the
// actual mip dimensions instead of silently dropping the guest offset.
[[nodiscard]] Id ShiftDynamicOffsetCoordinates(EmitContext& ctx,
                                                const IR::TextureInstInfo& info,
                                                const IR::Value& index, Id coords,
                                                const IR::Value& offset, Id lod,
                                                Id bias_lc, bool implicit_lod,
                                                bool lod_zero) {
    u32 dims{};
    bool arrayed{};
    switch (info.type) {
    case TextureType::Color1D:
        dims = 1;
        break;
    case TextureType::ColorArray1D:
        dims = 1;
        arrayed = true;
        break;
    case TextureType::Color2D:
    case TextureType::Color2DRect:
        dims = 2;
        break;
    case TextureType::ColorArray2D:
        dims = 2;
        arrayed = true;
        break;
    case TextureType::Color3D:
        dims = 3;
        break;
    case TextureType::ColorCube:
    case TextureType::ColorArrayCube:
        throw LogicError("Dynamic image offset on cube texture unsupported");
    case TextureType::Buffer:
        throw LogicError("Dynamic image offset on texel buffer unsupported");
    }
    Id spatial_coords{};
    if (!arrayed) {
        spatial_coords = coords;
    } else if (dims == 1) {
        spatial_coords = ctx.OpCompositeExtract(ctx.F32[1], coords, 0);
    } else {
        boost::container::static_vector<Id, 3> spatial;
        for (u32 i = 0; i < dims; ++i) {
            spatial.push_back(ctx.OpCompositeExtract(ctx.F32[1], coords, i));
        }
        spatial_coords = ctx.OpCompositeConstruct(
            ctx.F32[dims], std::span{spatial.data(), spatial.size()});
    }
    const Id image{TextureImage(ctx, info, index)};
    Id lod_u{};
    if (implicit_lod) {
        const Id sampler{Texture(ctx, info, index)};
        const Id query{ctx.OpImageQueryLod(ctx.F32[2], sampler, spatial_coords)};
        Id lod_f{};
        if (info.has_bias != 0) {
            const Id bias{info.has_lod_clamp != 0
                              ? ctx.OpCompositeExtract(ctx.F32[1], bias_lc, 0)
                              : bias_lc};
            lod_f = ctx.OpFAdd(ctx.F32[1],
                               ctx.OpCompositeExtract(ctx.F32[1], query, 1), bias);
        } else {
            lod_f = ctx.OpCompositeExtract(ctx.F32[1], query, 0);
        }
        const Id levels{ctx.OpImageQueryLevels(ctx.U32[1], image)};
        const Id max_level{ctx.OpISub(
            ctx.U32[1], ctx.OpUMax(ctx.U32[1], levels, ctx.Const(1U)), ctx.Const(1U))};
        const Id max_level_f{ctx.OpConvertUToF(ctx.F32[1], max_level)};
        lod_f = ctx.OpFMax(ctx.F32[1], lod_f, ctx.f32_zero_value);
        lod_f = ctx.OpFMin(ctx.F32[1], lod_f, max_level_f);
        lod_f = ctx.OpFloor(ctx.F32[1], lod_f);
        lod_u = ctx.OpConvertFToU(ctx.U32[1], lod_f);
    } else if (lod_zero) {
        lod_u = ctx.u32_zero_value;
    } else {
        const Id levels{ctx.OpImageQueryLevels(ctx.U32[1], image)};
        const Id max_level{ctx.OpISub(
            ctx.U32[1], ctx.OpUMax(ctx.U32[1], levels, ctx.Const(1U)), ctx.Const(1U))};
        const Id max_level_f{ctx.OpConvertUToF(ctx.F32[1], max_level)};
        Id lod_f{ctx.OpFMax(ctx.F32[1], lod, ctx.f32_zero_value)};
        lod_f = ctx.OpFMin(ctx.F32[1], lod_f, max_level_f);
        lod_f = ctx.OpFloor(ctx.F32[1], lod_f);
        lod_u = ctx.OpConvertFToU(ctx.U32[1], lod_f);
    }
    const Id size{ctx.OpImageQuerySizeLod(ctx.U32[dims], image, lod_u)};
    Id size_f{ctx.OpConvertUToF(ctx.F32[dims], size)};
    if (dims == 1) {
        size_f = ctx.OpFMax(ctx.F32[1], size_f, ctx.Const(1.0f));
    } else {
        boost::container::static_vector<Id, 3> ones;
        for (u32 i = 0; i < dims; ++i) {
            ones.push_back(ctx.Const(1.0f));
        }
        size_f = ctx.OpFMax(ctx.F32[dims], size_f,
                            ctx.ConstantComposite(
                                ctx.F32[dims], std::span{ones.data(), ones.size()}));
    }
    const Id raw_offset{ctx.Def(offset)};
    const bool scalar_offset{offset.Type() == IR::Type::U32};
    boost::container::static_vector<Id, 3> delta;
    for (u32 i = 0; i < dims; ++i) {
        Id raw{};
        if (scalar_offset) {
            if (i != 0) {
                throw LogicError("Dynamic image offset component missing");
            }
            raw = raw_offset;
        } else {
            raw = ctx.OpCompositeExtract(ctx.U32[1], raw_offset, i);
        }
        delta.push_back(ctx.OpConvertSToF(ctx.F32[1], ctx.OpBitcast(ctx.S32[1], raw)));
    }
    const Id delta_f{scalar_offset || dims == 1
                         ? delta[0]
                         : ctx.OpCompositeConstruct(
                               ctx.F32[dims], std::span{delta.data(), delta.size()})};
    if (dims == 1) {
        // OpCompositeConstruct cannot build a scalar delta vector.
        const Id shift{ctx.OpFDiv(ctx.F32[1], delta_f, size_f)};
        const Id shifted{ctx.OpFAdd(ctx.F32[1], spatial_coords, shift)};
        if (!arrayed) {
            return shifted;
        }
        return ctx.OpCompositeConstruct(
            ctx.F32[2], shifted, ctx.OpCompositeExtract(ctx.F32[1], coords, 1));
    }
    const Id shift{ctx.OpFDiv(ctx.F32[dims], delta_f, size_f)};
    const Id shifted{ctx.OpFAdd(ctx.F32[dims], spatial_coords, shift)};
    if (!arrayed) {
        return shifted;
    }
    boost::container::static_vector<Id, 4> rebuilt;
    for (u32 i = 0; i < dims; ++i) {
        rebuilt.push_back(ctx.OpCompositeExtract(ctx.F32[1], shifted, i));
    }
    rebuilt.push_back(ctx.OpCompositeExtract(ctx.F32[1], coords, dims));
    return ctx.OpCompositeConstruct(
        ctx.F32[dims + 1], std::span{rebuilt.data(), rebuilt.size()});
}
} // Anonymous namespace

Id EmitBindlessImageSampleImplicitLod(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBindlessImageSampleExplicitLod(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBindlessImageSampleDrefImplicitLod(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBindlessImageSampleDrefExplicitLod(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBindlessImageGather(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBindlessImageGatherDref(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBindlessImageFetch(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBindlessImageQueryDimensions(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBindlessImageQueryLod(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBindlessImageGradient(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBindlessImageRead(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBindlessImageWrite(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageSampleImplicitLod(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageSampleExplicitLod(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageSampleDrefImplicitLod(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageSampleDrefExplicitLod(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageGather(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageGatherDref(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageFetch(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageQueryDimensions(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageQueryLod(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageGradient(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageRead(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitBoundImageWrite(EmitContext&) {
    throw LogicError("Unreachable instruction");
}

Id EmitImageSampleImplicitLod(EmitContext& ctx, IR::Inst* inst, const IR::Value& index, Id coords,
                              Id bias_lc, const IR::Value& offset) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    const bool is_integer{IsTextureInteger(ctx, info)};
    const Id result_type{is_integer ? ctx.U32[4] : ctx.F32[4]};
    const bool dynamic_offset{IsDynamicImageOffset(offset)};
    const IR::Value operands_offset{dynamic_offset ? IR::Value{} : offset};
    Id color;
    if (ctx.stage == Stage::Fragment) {
        if (dynamic_offset) {
            coords = ShiftDynamicOffsetCoordinates(ctx, info, index, coords, offset, {},
                                                   bias_lc, true, false);
        }
        const ImageOperands operands(ctx, info.has_bias != 0, false, info.has_lod_clamp != 0,
                                     bias_lc, operands_offset);
        color = Emit(&EmitContext::OpImageSparseSampleImplicitLod,
                    &EmitContext::OpImageSampleImplicitLod, ctx, inst, result_type,
                    Texture(ctx, info, index), coords, operands.MaskOptional(), operands.Span());
    } else {
        // We can't use implicit lods on non-fragment stages on SPIR-V. Maxwell hardware behaves as
        // if the lod was explicitly zero.  This may change on Turing with implicit compute
        // derivatives
        const Id lod{ctx.Const(0.0f)};
        if (dynamic_offset) {
            coords = ShiftDynamicOffsetCoordinates(ctx, info, index, coords, offset, {},
                                                   {}, false, true);
        }
        const ImageOperands operands(ctx, false, true, info.has_lod_clamp != 0, lod, operands_offset);
        color = Emit(&EmitContext::OpImageSparseSampleExplicitLod,
                    &EmitContext::OpImageSampleExplicitLod, ctx, inst, result_type,
                    Texture(ctx, info, index), coords, operands.Mask(), operands.Span());
    }
    return is_integer ? ctx.OpBitcast(ctx.F32[4], color) : color;
}

Id EmitImageSampleExplicitLod(EmitContext& ctx, IR::Inst* inst, const IR::Value& index, Id coords,
                              Id lod, const IR::Value& offset) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    const bool is_integer{IsTextureInteger(ctx, info)};
    const Id result_type{is_integer ? ctx.U32[4] : ctx.F32[4]};
    const bool dynamic_offset{IsDynamicImageOffset(offset)};
    const IR::Value operands_offset{dynamic_offset ? IR::Value{} : offset};
    if (dynamic_offset) {
        coords = ShiftDynamicOffsetCoordinates(ctx, info, index, coords, offset, lod, {},
                                               false, false);
    }
    const ImageOperands operands(ctx, false, true, false, lod, operands_offset);

    Id result = Emit(&EmitContext::OpImageSparseSampleExplicitLod,
                     &EmitContext::OpImageSampleExplicitLod, ctx, inst, result_type,
                     Texture(ctx, info, index), coords, operands.Mask(), operands.Span());
#ifdef __ANDROID__
    if (!is_integer && Settings::values.fix_bloom_effects.GetValue()) {
        result = ctx.OpVectorTimesScalar(ctx.F32[4], result, ctx.Const(0.98f));
    }
#endif
    return is_integer ? ctx.OpBitcast(ctx.F32[4], result) : result;
}

Id EmitImageSampleDrefImplicitLod(EmitContext& ctx, IR::Inst* inst, const IR::Value& index,
                                  Id coords, Id dref, Id bias_lc, const IR::Value& offset) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    const bool dynamic_offset{IsDynamicImageOffset(offset)};
    const IR::Value operands_offset{dynamic_offset ? IR::Value{} : offset};
    if (ctx.stage == Stage::Fragment) {
        if (dynamic_offset) {
            coords = ShiftDynamicOffsetCoordinates(ctx, info, index, coords, offset, {},
                                                   bias_lc, true, false);
        }
        const ImageOperands operands(ctx, info.has_bias != 0, false, info.has_lod_clamp != 0,
                                     bias_lc, operands_offset);
        return Emit(&EmitContext::OpImageSparseSampleDrefImplicitLod,
                    &EmitContext::OpImageSampleDrefImplicitLod, ctx, inst, ctx.F32[1],
                    Texture(ctx, info, index), coords, dref, operands.MaskOptional(),
                    operands.Span());
    } else {
        // Implicit lods in compute behave on hardware as if sampling from LOD 0.
        // This check is to ensure all drivers behave this way.
        const Id lod{ctx.Const(0.0f)};
        if (dynamic_offset) {
            coords = ShiftDynamicOffsetCoordinates(ctx, info, index, coords, offset, {},
                                                   {}, false, true);
        }
        const ImageOperands operands(ctx, false, true, false, lod, operands_offset);
        return Emit(&EmitContext::OpImageSparseSampleDrefExplicitLod,
                    &EmitContext::OpImageSampleDrefExplicitLod, ctx, inst, ctx.F32[1],
                    Texture(ctx, info, index), coords, dref, operands.Mask(), operands.Span());
    }
}

Id EmitImageSampleDrefExplicitLod(EmitContext& ctx, IR::Inst* inst, const IR::Value& index,
                                  Id coords, Id dref, Id lod, const IR::Value& offset) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    const bool dynamic_offset{IsDynamicImageOffset(offset)};
    const IR::Value operands_offset{dynamic_offset ? IR::Value{} : offset};
    if (dynamic_offset) {
        coords = ShiftDynamicOffsetCoordinates(ctx, info, index, coords, offset, lod, {},
                                               false, false);
    }
    const ImageOperands operands(ctx, false, true, false, lod, operands_offset);
    return Emit(&EmitContext::OpImageSparseSampleDrefExplicitLod,
                &EmitContext::OpImageSampleDrefExplicitLod, ctx, inst, ctx.F32[1],
                Texture(ctx, info, index), coords, dref, operands.Mask(), operands.Span());
}

Id EmitImageGather(EmitContext& ctx, IR::Inst* inst, const IR::Value& index, Id coords,
                   const IR::Value& offset, const IR::Value& offset2) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    const bool is_integer{IsTextureInteger(ctx, info)};
    const Id result_type{is_integer ? ctx.U32[4] : ctx.F32[4]};
    if (ctx.profile.need_gather_subpixel_offset) {
        coords = ImageGatherSubpixelOffset(ctx, info, TextureImage(ctx, info, index), coords);
    }
    if (IsDynamicPtp(inst, offset, offset2)) {
        const Id texture{Texture(ctx, info, index)};
        const Id component{ctx.Const(info.gather_component)};
        const Id color{GatherDynamicPtp(ctx, is_integer, result_type, offset, offset2, [&](Id tap_offset) {
            return Decorate(ctx, inst,
                            ctx.OpImageGather(result_type, texture, coords, component,
                                              spv::ImageOperandsMask::Offset,
                                              std::span<const Id>{&tap_offset, 1}));
        })};
        return is_integer ? ctx.OpBitcast(ctx.F32[4], color) : color;
    }
    const ImageOperands image_operands(ctx, offset, offset2);
    const auto operands = PrepareGatherOperands(inst, image_operands);
    const Id color{Emit(&EmitContext::OpImageSparseGather, &EmitContext::OpImageGather, ctx, inst,
                        result_type, Texture(ctx, info, index), coords,
                        ctx.Const(info.gather_component), operands.mask,
                        operands.Span())};
    return is_integer ? ctx.OpBitcast(ctx.F32[4], color) : color;
}

Id EmitImageGatherDref(EmitContext& ctx, IR::Inst* inst, const IR::Value& index, Id coords,
                       const IR::Value& offset, const IR::Value& offset2, Id dref) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    const bool is_integer{IsTextureInteger(ctx, info)};
    const Id result_type{is_integer ? ctx.U32[4] : ctx.F32[4]};
    if (ctx.profile.need_gather_subpixel_offset) {
        coords = ImageGatherSubpixelOffset(ctx, info, TextureImage(ctx, info, index), coords);
    }
    if (IsDynamicPtp(inst, offset, offset2)) {
        const Id texture{Texture(ctx, info, index)};
        const Id color{GatherDynamicPtp(ctx, is_integer, result_type, offset, offset2, [&](Id tap_offset) {
            return Decorate(ctx, inst,
                            ctx.OpImageDrefGather(result_type, texture, coords, dref,
                                                  spv::ImageOperandsMask::Offset,
                                                  std::span<const Id>{&tap_offset, 1}));
        })};
        return is_integer ? ctx.OpBitcast(ctx.F32[4], color) : color;
    }
    const ImageOperands image_operands(ctx, offset, offset2);
    const auto operands = PrepareGatherOperands(inst, image_operands);
    const Id color{Emit(&EmitContext::OpImageSparseDrefGather, &EmitContext::OpImageDrefGather,
                        ctx, inst, result_type, Texture(ctx, info, index), coords, dref,
                        operands.mask, operands.Span())};
    return is_integer ? ctx.OpBitcast(ctx.F32[4], color) : color;
}

Id EmitImageFetch(EmitContext& ctx, IR::Inst* inst, const IR::Value& index, Id coords, Id offset,
                  Id lod, Id ms) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    const bool is_integer{IsTextureInteger(ctx, info)};
    const Id result_type{is_integer ? ctx.U32[4] : ctx.F32[4]};
    AddOffsetToCoordinates(ctx, info, coords, offset);
    if (info.type == TextureType::Buffer) {
        lod = Id{};
    }
    if (Sirit::ValidId(ms)) {
        // This image is multisampled, lod must be implicit
        lod = Id{};
    }
    const ImageOperands operands(lod, ms);
    const Id color{Emit(&EmitContext::OpImageSparseFetch, &EmitContext::OpImageFetch, ctx, inst,
                        result_type, TextureImage(ctx, info, index), coords,
                        operands.MaskOptional(), operands.Span())};
    return is_integer ? ctx.OpBitcast(ctx.F32[4], color) : color;
}

Id EmitImageQueryDimensions(EmitContext& ctx, IR::Inst* inst, const IR::Value& index, Id lod,
                            const IR::Value& skip_mips_val) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    const Id image{TextureImage(ctx, info, index)};
    const Id zero{ctx.u32_zero_value};
    const bool skip_mips{skip_mips_val.U1()};
    const auto mips{[&] { return skip_mips ? zero : ctx.OpImageQueryLevels(ctx.U32[1], image); }};
    const bool is_msaa{IsTextureMsaa(ctx, info)};
    const bool uses_lod{!is_msaa && info.type != TextureType::Buffer};
    const auto query{[&](Id type) {
        return uses_lod ? ctx.OpImageQuerySizeLod(type, image, lod)
                        : ctx.OpImageQuerySize(type, image);
    }};
    switch (info.type) {
    case TextureType::Color1D:
        return ctx.OpCompositeConstruct(ctx.U32[4], query(ctx.U32[1]), zero, zero, mips());
    case TextureType::ColorArray1D:
    case TextureType::Color2D:
    case TextureType::ColorCube:
    case TextureType::Color2DRect:
        return ctx.OpCompositeConstruct(ctx.U32[4], query(ctx.U32[2]), zero, mips());
    case TextureType::ColorArray2D:
    case TextureType::Color3D:
    case TextureType::ColorArrayCube:
        return ctx.OpCompositeConstruct(ctx.U32[4], query(ctx.U32[3]), mips());
    case TextureType::Buffer:
        return ctx.OpCompositeConstruct(ctx.U32[4], query(ctx.U32[1]), zero, zero, mips());
    }
    throw LogicError("Unspecified image type {}", info.type.Value());
}

Id EmitImageQueryLod(EmitContext& ctx, IR::Inst* inst, const IR::Value& index, Id coords) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    const Id zero{ctx.f32_zero_value};
    const Id sampler{Texture(ctx, info, index)};
    return ctx.OpCompositeConstruct(ctx.F32[4], ctx.OpImageQueryLod(ctx.F32[2], sampler, coords),
                                    zero, zero);
}

Id EmitImageGradient(EmitContext& ctx, IR::Inst* inst, const IR::Value& index, Id coords,
                     Id derivatives, const IR::Value& offset, Id lod_clamp) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    const bool is_integer{IsTextureInteger(ctx, info)};
    const Id result_type{is_integer ? ctx.U32[4] : ctx.F32[4]};
    const bool dynamic_offset{IsDynamicImageOffset(offset)};
    if (dynamic_offset) {
        if (info.num_derivatives == 3) {
            throw LogicError("Dynamic image offset on 3D gradient unsupported");
        }
        coords = ShiftDynamicOffsetCoordinates(ctx, info, index, coords, offset, {},
                                               {}, false, true);
    }
    const IR::Value operands_offset{dynamic_offset ? IR::Value{} : offset};
    const auto operands = info.num_derivatives == 3
                              ? ImageOperands(ctx, info.has_lod_clamp != 0, derivatives,
                                              ctx.Def(operands_offset), {}, lod_clamp)
                              : ImageOperands(ctx, info.has_lod_clamp != 0, derivatives,
                                              info.num_derivatives, operands_offset, lod_clamp);
    const Id color{Emit(&EmitContext::OpImageSparseSampleExplicitLod,
                        &EmitContext::OpImageSampleExplicitLod, ctx, inst, result_type,
                        Texture(ctx, info, index), coords, operands.Mask(), operands.Span())};
    return is_integer ? ctx.OpBitcast(ctx.F32[4], color) : color;
}

Id EmitImageRead(EmitContext& ctx, IR::Inst* inst, const IR::Value& index, Id coords) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    if (info.image_format == ImageFormat::Typeless && !ctx.profile.support_typeless_image_loads) {
        LOG_WARNING(Shader_SPIRV, "Typeless image read not supported by host");
        return ctx.ConstantNull(ctx.U32[4]);
    }
    const auto [image, is_integer, is_signed] = Image(ctx, index, info);
    const Id result_type{is_signed ? ctx.S32[4] : is_integer ? ctx.U32[4] : ctx.F32[4]};
    Id color{Emit(&EmitContext::OpImageSparseRead, &EmitContext::OpImageRead, ctx, inst,
                  result_type, image, coords, std::nullopt, std::span<const Id>{})};
    if (!is_integer || is_signed) {
        color = ctx.OpBitcast(ctx.U32[4], color);
    }
    return color;
}

void EmitImageWrite(EmitContext& ctx, IR::Inst* inst, const IR::Value& index, Id coords, Id color) {
    const auto info{inst->Flags<IR::TextureInstInfo>()};
    const auto [image, is_integer, is_signed] = Image(ctx, index, info);
    if (is_signed) {
        color = ctx.OpBitcast(ctx.S32[4], color);
    } else if (!is_integer) {
        color = ctx.OpBitcast(ctx.F32[4], color);
    }
    ctx.OpImageWrite(image, coords, color);
}

Id EmitIsTextureScaled(EmitContext& ctx, const IR::Value& index) {
    if (ctx.profile.unified_descriptor_binding) {
        const Id member_index{ctx.Const(ctx.rescaling_textures_member_index)};
        return IsScaled(ctx, index, member_index, ctx.texture_rescaling_index);
    } else {
        const Id composite{ctx.OpLoad(ctx.F32[4], ctx.rescaling_uniform_constant)};
        const Id mask_f32{ctx.OpCompositeExtract(ctx.F32[1], composite, 0u)};
        const Id mask{ctx.OpBitcast(ctx.U32[1], mask_f32)};
        return BitTest(ctx, mask, ctx.Def(index));
    }
}

Id EmitIsImageScaled(EmitContext& ctx, const IR::Value& index) {
    if (ctx.profile.unified_descriptor_binding) {
        const Id member_index{ctx.Const(ctx.rescaling_images_member_index)};
        return IsScaled(ctx, index, member_index, ctx.image_rescaling_index);
    } else {
        const Id composite{ctx.OpLoad(ctx.F32[4], ctx.rescaling_uniform_constant)};
        const Id mask_f32{ctx.OpCompositeExtract(ctx.F32[1], composite, 1u)};
        const Id mask{ctx.OpBitcast(ctx.U32[1], mask_f32)};
        return BitTest(ctx, mask, ctx.Def(index));
    }
}

} // namespace Shader::Backend::SPIRV
