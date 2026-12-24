// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <bit>

#include "shader_recompiler/backend/spirv/emit_spirv.h"
#include "shader_recompiler/backend/spirv/emit_spirv_instructions.h"
#include "shader_recompiler/backend/spirv/spirv_emit_context.h"
#include "shader_recompiler/frontend/ampere/native_indirect_cbuf.h"

namespace Shader::Backend::SPIRV {
namespace {
Id SharedPointer(EmitContext& ctx, Id offset, u32 index_offset = 0) {
    const Id shift_id{ctx.Const(2U)};
    Id index{ctx.OpShiftRightArithmetic(ctx.U32[1], offset, shift_id)};
    if (index_offset > 0) {
        index = ctx.OpIAdd(ctx.U32[1], index, ctx.Const(index_offset));
    }
    return ctx.uses_explicit_workgroup_layout
               ? ctx.OpAccessChain(ctx.shared_u32, ctx.shared_memory_u32, ctx.u32_zero_value, index)
               : ctx.OpAccessChain(ctx.shared_u32, ctx.shared_memory_u32, index);
}

Id StorageIndex(EmitContext& ctx, const IR::Value& offset, size_t element_size) {
    if (offset.IsImmediate()) {
        const u32 imm_offset{static_cast<u32>(offset.U32() / element_size)};
        return ctx.Const(imm_offset);
    }
    const u32 shift{static_cast<u32>(std::countr_zero(element_size))};
    const Id index{ctx.Def(offset)};
    if (shift == 0) {
        return index;
    }
    const Id shift_id{ctx.Const(shift)};
    return ctx.OpShiftRightLogical(ctx.U32[1], index, shift_id);
}

Id StoragePointer(EmitContext& ctx, const StorageTypeDefinition& type_def,
                  Id StorageDefinitions::*member_ptr, const IR::Value& binding,
                  const IR::Value& offset, size_t element_size) {
    if (!binding.IsImmediate()) {
        throw NotImplementedException("Dynamic storage buffer indexing");
    }
    const Id ssbo{ctx.ssbos[binding.U32()].*member_ptr};
    const Id index{StorageIndex(ctx, offset, element_size)};
    return ctx.OpAccessChain(type_def.element, ssbo, ctx.u32_zero_value, index);
}

// Native Compute admission keeps arbitrary dynamic U32 atomic offsets by
// proving them against the live CBUF descriptor size word at runtime. The
// uniform CBUF block is already bound; the size word sits at byte offset +8
// of the 16-byte NVN storage descriptor. Out-of-bounds or misaligned accesses
// are skipped and return zero instead of issuing an out-of-range atomic.
template <typename Emit>
Id NativeStorageAtomicGuarded(EmitContext& ctx, const IR::Value& binding,
                              const IR::Value& offset, u32 width, Id result_type,
                              Emit&& emit) {
    if (!Shader::Ampere::NativeSpirvCbufBoundsActive() || offset.IsImmediate()) {
        return emit();
    }
    if (!binding.IsImmediate() || binding.Type() != Shader::IR::Type::U32 ||
        binding.U32() >= ctx.native_storage_bounds_ready.size() ||
        !ctx.native_storage_bounds_ready[binding.U32()]) {
        throw NotImplementedException("Native storage atomic CBUF bounds unavailable");
    }
    const u32 slot = binding.U32();
    const u32 bank = ctx.native_storage_cbuf_bank[slot];
    const u32 cbuf_offset = ctx.native_storage_cbuf_offset[slot];
    if (bank >= ctx.cbufs.size() || !Sirit::ValidId(ctx.cbufs[bank].U32) ||
        !Sirit::ValidId(ctx.uniform_types.U32) || (cbuf_offset & 7U) ||
        cbuf_offset > 65536U - 16U) {
        throw NotImplementedException("Native storage atomic CBUF size view unavailable");
    }
    const Id offset_bytes{ctx.Def(offset)};
    const Id size_offset{ctx.Const(cbuf_offset / 4U + 2U)};
    const Id size_pointer{ctx.OpAccessChain(ctx.uniform_types.U32, ctx.cbufs[bank].U32,
                                             ctx.u32_zero_value, size_offset)};
    const Id size{ctx.OpLoad(ctx.U32[1], size_pointer)};
    const Id enough{ctx.OpUGreaterThanEqual(ctx.U1, size, ctx.Const(width))};
    const Id limit{ctx.OpISub(ctx.U32[1], size, ctx.Const(width))};
    const Id fits{ctx.OpULessThanEqual(ctx.U1, offset_bytes, limit)};
    const Id aligned{ctx.OpIEqual(
        ctx.U1,
        ctx.OpBitwiseAnd(ctx.U32[1], offset_bytes, ctx.Const(width - 1U)),
        ctx.u32_zero_value)};
    const Id ok{ctx.OpLogicalAnd(
        ctx.U1, enough, ctx.OpLogicalAnd(ctx.U1, fits, aligned))};
    const Id then_label{ctx.OpLabel()};
    const Id else_label{ctx.OpLabel()};
    const Id merge_label{ctx.OpLabel()};
    ctx.OpSelectionMerge(merge_label, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(ok, then_label, else_label);
    ctx.AddLabel(then_label);
    const Id value{emit()};
    ctx.OpBranch(merge_label);
    ctx.AddLabel(else_label);
    const Id skipped{ctx.ConstantNull(result_type)};
    ctx.OpBranch(merge_label);
    ctx.AddLabel(merge_label);
    return ctx.OpPhi(result_type, value, then_label, skipped, else_label);
}

std::pair<Id, Id> AtomicArgs(EmitContext& ctx) {
    const Id scope{ctx.Const(static_cast<u32>(spv::Scope::Device))};
    const Id semantics{ctx.u32_zero_value};
    return {scope, semantics};
}

Id SharedAtomicU32(EmitContext& ctx, Id offset, Id value,
                   Id (Sirit::Module::*atomic_func)(Id, Id, Id, Id, Id)) {
    const Id pointer{SharedPointer(ctx, offset)};
    const auto [scope, semantics]{AtomicArgs(ctx)};
    return (ctx.*atomic_func)(ctx.U32[1], pointer, scope, semantics, value);
}

Id StorageAtomicU32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset, Id value,
                    Id (Sirit::Module::*atomic_func)(Id, Id, Id, Id, Id)) {
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32), ctx.U32[1], [&] {
            const Id pointer{StoragePointer(ctx, ctx.storage_types.U32,
                                            &StorageDefinitions::U32, binding,
                                            offset, sizeof(u32))};
            const auto [scope, semantics]{AtomicArgs(ctx)};
            return (ctx.*atomic_func)(ctx.U32[1], pointer, scope, semantics, value);
        });
}

Id StorageAtomicU64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset, Id value,
                    Id (Sirit::Module::*atomic_func)(Id, Id, Id, Id, Id),
                    Id (Sirit::Module::*non_atomic_func)(Id, Id, Id)) {
    if (!ctx.profile.support_descriptor_aliasing) {
        LOG_WARNING(Shader_SPIRV, "Descriptor aliasing not supported, this cannot be atomic.");
        return ctx.ConstantNull(ctx.U64);
    }

    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u64), ctx.U64, [&] {
            if (ctx.profile.support_int64_atomics) {
                const Id pointer{StoragePointer(ctx, ctx.storage_types.U64,
                                                &StorageDefinitions::U64, binding,
                                                offset, sizeof(u64))};
                const auto [scope, semantics]{AtomicArgs(ctx)};
                return (ctx.*atomic_func)(ctx.U64, pointer, scope, semantics, value);
            }
            LOG_WARNING(Shader_SPIRV, "Int64 atomics not supported, fallback to non-atomic");
            const Id pointer{StoragePointer(ctx, ctx.storage_types.U32x2,
                                            &StorageDefinitions::U32x2, binding,
                                            offset, sizeof(u32[2]))};
            const Id original_value{ctx.OpBitcast(ctx.U64, ctx.OpLoad(ctx.U32[2], pointer))};
            const Id result{(ctx.*non_atomic_func)(ctx.U64, value, original_value)};
            ctx.OpStore(pointer, ctx.OpBitcast(ctx.U32[2], result));
            return original_value;
        });
}

Id StorageAtomicU32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset, Id value,
                      Id (Sirit::Module::*non_atomic_func)(Id, Id, Id)) {
    if (!ctx.profile.support_descriptor_aliasing) {
        LOG_WARNING(Shader_SPIRV, "Descriptor aliasing not supported, this cannot be atomic.");
        return ctx.ConstantNull(ctx.U32[2]);
    }

    LOG_WARNING(Shader_SPIRV, "Int64 atomics not supported, fallback to non-atomic");
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32[2]), ctx.U32[2], [&] {
            const Id pointer{StoragePointer(ctx, ctx.storage_types.U32x2,
                                            &StorageDefinitions::U32x2, binding,
                                            offset, sizeof(u32[2]))};
            const Id original_value{ctx.OpLoad(ctx.U32[2], pointer)};
            const Id result{(ctx.*non_atomic_func)(ctx.U32[2], value, original_value)};
            ctx.OpStore(pointer, result);
            return original_value;
        });
}
} // Anonymous namespace

Id EmitSharedAtomicIAdd32(EmitContext& ctx, Id offset, Id value) {
    return SharedAtomicU32(ctx, offset, value, &Sirit::Module::OpAtomicIAdd);
}

Id EmitSharedAtomicSMin32(EmitContext& ctx, Id offset, Id value) {
    return SharedAtomicU32(ctx, offset, value, &Sirit::Module::OpAtomicSMin);
}

Id EmitSharedAtomicUMin32(EmitContext& ctx, Id offset, Id value) {
    return SharedAtomicU32(ctx, offset, value, &Sirit::Module::OpAtomicUMin);
}

Id EmitSharedAtomicSMax32(EmitContext& ctx, Id offset, Id value) {
    return SharedAtomicU32(ctx, offset, value, &Sirit::Module::OpAtomicSMax);
}

Id EmitSharedAtomicUMax32(EmitContext& ctx, Id offset, Id value) {
    return SharedAtomicU32(ctx, offset, value, &Sirit::Module::OpAtomicUMax);
}

Id EmitSharedAtomicInc32(EmitContext& ctx, Id offset, Id value) {
    const Id shift_id{ctx.Const(2U)};
    const Id index{ctx.OpShiftRightArithmetic(ctx.U32[1], offset, shift_id)};
    return ctx.OpFunctionCall(ctx.U32[1], ctx.increment_cas_shared, index, value);
}

Id EmitSharedAtomicDec32(EmitContext& ctx, Id offset, Id value) {
    const Id shift_id{ctx.Const(2U)};
    const Id index{ctx.OpShiftRightArithmetic(ctx.U32[1], offset, shift_id)};
    return ctx.OpFunctionCall(ctx.U32[1], ctx.decrement_cas_shared, index, value);
}

Id EmitSharedAtomicAnd32(EmitContext& ctx, Id offset, Id value) {
    return SharedAtomicU32(ctx, offset, value, &Sirit::Module::OpAtomicAnd);
}

Id EmitSharedAtomicOr32(EmitContext& ctx, Id offset, Id value) {
    return SharedAtomicU32(ctx, offset, value, &Sirit::Module::OpAtomicOr);
}

Id EmitSharedAtomicXor32(EmitContext& ctx, Id offset, Id value) {
    return SharedAtomicU32(ctx, offset, value, &Sirit::Module::OpAtomicXor);
}

Id EmitSharedAtomicExchange32(EmitContext& ctx, Id offset, Id value) {
    return SharedAtomicU32(ctx, offset, value, &Sirit::Module::OpAtomicExchange);
}

Id EmitSharedAtomicCompareExchange32(EmitContext& ctx, Id offset, Id comparator, Id value) {
    const Id pointer{SharedPointer(ctx, offset)};
    const auto [scope, semantics]{AtomicArgs(ctx)};
    return ctx.OpAtomicCompareExchange(ctx.U32[1], pointer, scope, semantics, semantics, value,
                                       comparator);
}

Id EmitSharedAtomicExchange64(EmitContext& ctx, Id offset, Id value) {
    if (ctx.profile.support_shared_int64_atomics && ctx.uses_explicit_workgroup_layout) {
        const Id shift_id{ctx.Const(3U)};
        const Id index{ctx.OpShiftRightArithmetic(ctx.U32[1], offset, shift_id)};
        const Id pointer{
            ctx.OpAccessChain(ctx.shared_u64, ctx.shared_memory_u64, ctx.u32_zero_value, index)};
        const auto [scope, semantics]{AtomicArgs(ctx)};
        return ctx.OpAtomicExchange(ctx.U64, pointer, scope, semantics, value);
    }
    LOG_WARNING(Shader_SPIRV, "Int64 atomics not supported, fallback to non-atomic");
    const Id pointer_1{SharedPointer(ctx, offset, 0)};
    const Id pointer_2{SharedPointer(ctx, offset, 1)};
    const Id value_1{ctx.OpLoad(ctx.U32[1], pointer_1)};
    const Id value_2{ctx.OpLoad(ctx.U32[1], pointer_2)};
    const Id new_vector{ctx.OpBitcast(ctx.U32[2], value)};
    ctx.OpStore(pointer_1, ctx.OpCompositeExtract(ctx.U32[1], new_vector, 0U));
    ctx.OpStore(pointer_2, ctx.OpCompositeExtract(ctx.U32[1], new_vector, 1U));
    return ctx.OpBitcast(ctx.U64, ctx.OpCompositeConstruct(ctx.U32[2], value_1, value_2));
}

Id EmitSharedAtomicExchange32x2(EmitContext& ctx, Id offset, Id value) {
    LOG_WARNING(Shader_SPIRV, "Int64 atomics not supported, fallback to non-atomic");
    const Id pointer_1{SharedPointer(ctx, offset, 0)};
    const Id pointer_2{SharedPointer(ctx, offset, 1)};
    const Id value_1{ctx.OpLoad(ctx.U32[1], pointer_1)};
    const Id value_2{ctx.OpLoad(ctx.U32[1], pointer_2)};
    const Id new_vector{ctx.OpBitcast(ctx.U32[2], value)};
    ctx.OpStore(pointer_1, ctx.OpCompositeExtract(ctx.U32[1], new_vector, 0U));
    ctx.OpStore(pointer_2, ctx.OpCompositeExtract(ctx.U32[1], new_vector, 1U));
    return ctx.OpCompositeConstruct(ctx.U32[2], value_1, value_2);
}

Id EmitStorageAtomicIAdd32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value) {
    return StorageAtomicU32(ctx, binding, offset, value, &Sirit::Module::OpAtomicIAdd);
}

Id EmitStorageAtomicSMin32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value) {
    return StorageAtomicU32(ctx, binding, offset, value, &Sirit::Module::OpAtomicSMin);
}

Id EmitStorageAtomicUMin32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value) {
    return StorageAtomicU32(ctx, binding, offset, value, &Sirit::Module::OpAtomicUMin);
}

Id EmitStorageAtomicSMax32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value) {
    return StorageAtomicU32(ctx, binding, offset, value, &Sirit::Module::OpAtomicSMax);
}

Id EmitStorageAtomicUMax32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value) {
    return StorageAtomicU32(ctx, binding, offset, value, &Sirit::Module::OpAtomicUMax);
}

Id EmitStorageAtomicInc32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                          Id value) {
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32), ctx.U32[1], [&] {
            const Id ssbo{ctx.ssbos[binding.U32()].U32};
            const Id base_index{StorageIndex(ctx, offset, sizeof(u32))};
            return ctx.OpFunctionCall(ctx.U32[1], ctx.increment_cas_ssbo, base_index, value, ssbo);
        });
}

Id EmitStorageAtomicDec32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                          Id value) {
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32), ctx.U32[1], [&] {
            const Id ssbo{ctx.ssbos[binding.U32()].U32};
            const Id base_index{StorageIndex(ctx, offset, sizeof(u32))};
            return ctx.OpFunctionCall(ctx.U32[1], ctx.decrement_cas_ssbo, base_index, value, ssbo);
        });
}

Id EmitStorageAtomicAnd32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                          Id value) {
    return StorageAtomicU32(ctx, binding, offset, value, &Sirit::Module::OpAtomicAnd);
}

Id EmitStorageAtomicOr32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                         Id value) {
    return StorageAtomicU32(ctx, binding, offset, value, &Sirit::Module::OpAtomicOr);
}

Id EmitStorageAtomicXor32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                          Id value) {
    return StorageAtomicU32(ctx, binding, offset, value, &Sirit::Module::OpAtomicXor);
}

Id EmitStorageAtomicExchange32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                               Id value) {
    return StorageAtomicU32(ctx, binding, offset, value, &Sirit::Module::OpAtomicExchange);
}

/// Stores value if the storage word equals comparator; returns the old word.
Id EmitStorageAtomicCompareExchange32(EmitContext& ctx, const IR::Value& binding,
                                      const IR::Value& offset, Id comparator, Id value) {
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32), ctx.U32[1], [&] {
            const Id pointer{StoragePointer(ctx, ctx.storage_types.U32,
                                            &StorageDefinitions::U32, binding,
                                            offset, sizeof(u32))};
            const auto [scope, semantics]{AtomicArgs(ctx)};
            return ctx.OpAtomicCompareExchange(ctx.U32[1], pointer, scope, semantics,
                                               semantics, value, comparator);
        });
}

Id EmitStorageAtomicIAdd64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value) {
    return StorageAtomicU64(ctx, binding, offset, value, &Sirit::Module::OpAtomicIAdd,
                            &Sirit::Module::OpIAdd);
}

Id EmitStorageAtomicSMin64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value) {
    return StorageAtomicU64(ctx, binding, offset, value, &Sirit::Module::OpAtomicSMin,
                            &Sirit::Module::OpSMin);
}

Id EmitStorageAtomicUMin64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value) {
    return StorageAtomicU64(ctx, binding, offset, value, &Sirit::Module::OpAtomicUMin,
                            &Sirit::Module::OpUMin);
}

Id EmitStorageAtomicSMax64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value) {
    return StorageAtomicU64(ctx, binding, offset, value, &Sirit::Module::OpAtomicSMax,
                            &Sirit::Module::OpSMax);
}

Id EmitStorageAtomicUMax64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value) {
    return StorageAtomicU64(ctx, binding, offset, value, &Sirit::Module::OpAtomicUMax,
                            &Sirit::Module::OpUMax);
}

Id EmitStorageAtomicAnd64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                          Id value) {
    return StorageAtomicU64(ctx, binding, offset, value, &Sirit::Module::OpAtomicAnd,
                            &Sirit::Module::OpBitwiseAnd);
}

Id EmitStorageAtomicOr64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                         Id value) {
    return StorageAtomicU64(ctx, binding, offset, value, &Sirit::Module::OpAtomicOr,
                            &Sirit::Module::OpBitwiseOr);
}

Id EmitStorageAtomicXor64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                          Id value) {
    return StorageAtomicU64(ctx, binding, offset, value, &Sirit::Module::OpAtomicXor,
                            &Sirit::Module::OpBitwiseXor);
}

Id EmitStorageAtomicExchange64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                               Id value) {
    // Match the other 64-bit SSBO atomics: no typed alias means no valid
    // pointer. Do not construct an access chain with an undeclared ID.
    if (!ctx.profile.support_descriptor_aliasing) {
        LOG_WARNING(Shader_SPIRV, "Descriptor aliasing not supported, this cannot be atomic.");
        return ctx.ConstantNull(ctx.U64);
    }
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u64), ctx.U64, [&] {
            if (ctx.profile.support_int64_atomics) {
                const Id pointer{StoragePointer(ctx, ctx.storage_types.U64,
                                                &StorageDefinitions::U64, binding,
                                                offset, sizeof(u64))};
                const auto [scope, semantics]{AtomicArgs(ctx)};
                return ctx.OpAtomicExchange(ctx.U64, pointer, scope, semantics, value);
            }
            LOG_WARNING(Shader_SPIRV, "Int64 atomics not supported, fallback to non-atomic");
            const Id pointer{StoragePointer(ctx, ctx.storage_types.U32x2,
                                            &StorageDefinitions::U32x2, binding,
                                            offset, sizeof(u32[2]))};
            const Id original{ctx.OpBitcast(ctx.U64, ctx.OpLoad(ctx.U32[2], pointer))};
            ctx.OpStore(pointer, ctx.OpBitcast(ctx.U32[2], value));
            return original;
        });
}

Id EmitStorageAtomicIAdd32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                             Id value) {
    return StorageAtomicU32x2(ctx, binding, offset, value, &Sirit::Module::OpIAdd);
}

Id EmitStorageAtomicSMin32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                             Id value) {
    return StorageAtomicU32x2(ctx, binding, offset, value, &Sirit::Module::OpSMin);
}

Id EmitStorageAtomicUMin32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                             Id value) {
    return StorageAtomicU32x2(ctx, binding, offset, value, &Sirit::Module::OpUMin);
}

Id EmitStorageAtomicSMax32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                             Id value) {
    return StorageAtomicU32x2(ctx, binding, offset, value, &Sirit::Module::OpSMax);
}

Id EmitStorageAtomicUMax32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                             Id value) {
    return StorageAtomicU32x2(ctx, binding, offset, value, &Sirit::Module::OpUMax);
}

Id EmitStorageAtomicAnd32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                            Id value) {
    return StorageAtomicU32x2(ctx, binding, offset, value, &Sirit::Module::OpBitwiseAnd);
}

Id EmitStorageAtomicOr32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value) {
    return StorageAtomicU32x2(ctx, binding, offset, value, &Sirit::Module::OpBitwiseOr);
}

Id EmitStorageAtomicXor32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                            Id value) {
    return StorageAtomicU32x2(ctx, binding, offset, value, &Sirit::Module::OpBitwiseXor);
}

Id EmitStorageAtomicExchange32x2(EmitContext& ctx, const IR::Value& binding,
                                 const IR::Value& offset, Id value) {
    if (!ctx.profile.support_descriptor_aliasing) {
        LOG_WARNING(Shader_SPIRV, "Descriptor aliasing not supported, this cannot be atomic.");
        return ctx.ConstantNull(ctx.U32[2]);
    }
    LOG_WARNING(Shader_SPIRV, "Int64 atomics not supported, fallback to non-atomic");
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32[2]), ctx.U32[2], [&] {
            const Id pointer{StoragePointer(ctx, ctx.storage_types.U32x2,
                                            &StorageDefinitions::U32x2, binding,
                                            offset, sizeof(u32[2]))};
            const Id original{ctx.OpLoad(ctx.U32[2], pointer)};
            ctx.OpStore(pointer, value);
            return original;
        });
}

Id EmitStorageAtomicAddF32(EmitContext& ctx, IR::Inst* inst, const IR::Value& binding,
                           const IR::Value& offset, Id value) {
    // The subgroup form returns nothing useful: only for an add whose old value nobody reads.
    const bool subgroup{ctx.f32_add_subgroup.value != 0 && !inst->HasUses()};
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32), ctx.F32[1], [&] {
            const Id ssbo{ctx.ssbos[binding.U32()].U32};
            const Id base_index{StorageIndex(ctx, offset, sizeof(u32))};
            return ctx.OpFunctionCall(ctx.F32[1],
                                      subgroup ? ctx.f32_add_subgroup : ctx.f32_add_cas,
                                      base_index, value, ssbo);
        });
}

Id EmitStorageAtomicAddF16x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                             Id value) {
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32), ctx.U32[1], [&] {
            const Id ssbo{ctx.ssbos[binding.U32()].U32};
            const Id base_index{StorageIndex(ctx, offset, sizeof(u32))};
            const Id result{ctx.OpFunctionCall(ctx.F16[2], ctx.f16x2_add_cas, base_index, value, ssbo)};
            return ctx.OpBitcast(ctx.U32[1], result);
        });
}

Id EmitStorageAtomicAddF32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                             Id value) {
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32), ctx.U32[1], [&] {
            const Id ssbo{ctx.ssbos[binding.U32()].U32};
            const Id base_index{StorageIndex(ctx, offset, sizeof(u32))};
            const Id result{ctx.OpFunctionCall(ctx.F32[2], ctx.f32x2_add_cas, base_index, value, ssbo)};
            return ctx.OpPackHalf2x16(ctx.U32[1], result);
        });
}

Id EmitStorageAtomicMinF16x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                             Id value) {
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32), ctx.U32[1], [&] {
            const Id ssbo{ctx.ssbos[binding.U32()].U32};
            const Id base_index{StorageIndex(ctx, offset, sizeof(u32))};
            const Id result{ctx.OpFunctionCall(ctx.F16[2], ctx.f16x2_min_cas, base_index, value, ssbo)};
            return ctx.OpBitcast(ctx.U32[1], result);
        });
}

Id EmitStorageAtomicMinF32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                             Id value) {
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32), ctx.U32[1], [&] {
            const Id ssbo{ctx.ssbos[binding.U32()].U32};
            const Id base_index{StorageIndex(ctx, offset, sizeof(u32))};
            const Id result{ctx.OpFunctionCall(ctx.F32[2], ctx.f32x2_min_cas, base_index, value, ssbo)};
            return ctx.OpPackHalf2x16(ctx.U32[1], result);
        });
}

Id EmitStorageAtomicMaxF16x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                             Id value) {
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32), ctx.U32[1], [&] {
            const Id ssbo{ctx.ssbos[binding.U32()].U32};
            const Id base_index{StorageIndex(ctx, offset, sizeof(u32))};
            const Id result{ctx.OpFunctionCall(ctx.F16[2], ctx.f16x2_max_cas, base_index, value, ssbo)};
            return ctx.OpBitcast(ctx.U32[1], result);
        });
}

Id EmitStorageAtomicMaxF32x2(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                             Id value) {
    return NativeStorageAtomicGuarded(
        ctx, binding, offset, sizeof(u32), ctx.U32[1], [&] {
            const Id ssbo{ctx.ssbos[binding.U32()].U32};
            const Id base_index{StorageIndex(ctx, offset, sizeof(u32))};
            const Id result{ctx.OpFunctionCall(ctx.F32[2], ctx.f32x2_max_cas, base_index, value, ssbo)};
            return ctx.OpPackHalf2x16(ctx.U32[1], result);
        });
}

Id EmitGlobalAtomicIAdd32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicSMin32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicUMin32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicSMax32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicUMax32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicInc32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicDec32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicAnd32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicOr32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicXor32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicExchange32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

/// Global compare-exchange through the routing function; returns the old word.
Id EmitGlobalAtomicCompareExchange32(EmitContext& ctx, const IR::Value& address, Id comparator,
                                     Id value) {
    if (!ctx.profile.support_int64) {
        throw NotImplementedException("Global atomic addressing requires 64-bit integers");
    }
    if (!Sirit::ValidId(ctx.atomic_cas_global_func_u32)) {
        throw NotImplementedException("Global atomic compare-exchange with no routable storage buffer");
    }
    return ctx.OpFunctionCall(ctx.U32[1], ctx.atomic_cas_global_func_u32, ctx.Def(address),
                              comparator, value);
}

Id EmitGlobalAtomicIAdd64(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicSMin64(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicUMin64(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicSMax64(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicUMax64(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicInc64(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicDec64(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicAnd64(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicOr64(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicXor64(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicExchange64(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicIAdd32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicSMin32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicUMin32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicSMax32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicUMax32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicInc32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicDec32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicAnd32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicOr32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicXor32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicExchange32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicAddF32(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicAddF16x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicAddF32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicMinF16x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicMinF32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicMaxF16x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

Id EmitGlobalAtomicMaxF32x2(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

} // namespace Shader::Backend::SPIRV
