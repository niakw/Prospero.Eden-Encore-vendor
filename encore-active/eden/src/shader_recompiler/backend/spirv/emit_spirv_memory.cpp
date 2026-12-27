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
Id StorageIndex(EmitContext& ctx, const IR::Value& offset, size_t element_size,
                u32 index_offset = 0) {
    if (offset.IsImmediate()) {
        const u32 imm_offset{static_cast<u32>(offset.U32() / element_size) + index_offset};
        return ctx.Const(imm_offset);
    }
    const u32 shift{static_cast<u32>(std::countr_zero(element_size))};
    Id index{ctx.Def(offset)};
    if (shift != 0) {
        const Id shift_id{ctx.Const(shift)};
        index = ctx.OpShiftRightLogical(ctx.U32[1], index, shift_id);
    }
    if (index_offset != 0) {
        index = ctx.OpIAdd(ctx.U32[1], index, ctx.Const(index_offset));
    }
    return index;
}

Id StoragePointer(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                  const StorageTypeDefinition& type_def, size_t element_size,
                  Id StorageDefinitions::*member_ptr, u32 index_offset = 0) {
    if (!binding.IsImmediate()) {
        throw NotImplementedException("Dynamic storage buffer indexing");
    }
    const Id ssbo{ctx.ssbos[binding.U32()].*member_ptr};
    const Id index{StorageIndex(ctx, offset, element_size, index_offset)};
    return ctx.OpAccessChain(type_def.element, ssbo, ctx.u32_zero_value, index);
}

// Native QMD3 Compute plain storage accesses (loads, stores and the CAS-loop
// fallback) validate the element index against the live CBUF descriptor size
// word before touching the SSBO, exactly like the dynamic atomic emitter. A
// clean null descriptor record reads length zero: reads return zero and
// stores are skipped. Other stages and non-native compiles keep their
// original emission.
[[nodiscard]] bool NativeComputeStorageGuardActive(const EmitContext& ctx) {
    return Shader::Ampere::NativeSpirvCbufBoundsActive() &&
           ctx.stage == Shader::Stage::Compute;
}

[[nodiscard]] Id NativeStorageLiveSize(EmitContext& ctx, const IR::Value& binding) {
    if (!binding.IsImmediate() || binding.Type() != Shader::IR::Type::U32 ||
        binding.U32() >= ctx.native_storage_bounds_ready.size() ||
        !ctx.native_storage_bounds_ready[binding.U32()]) {
        throw NotImplementedException("Native storage CBUF bounds unavailable");
    }
    const u32 slot = binding.U32();
    const u32 bank = ctx.native_storage_cbuf_bank[slot];
    const u32 cbuf_offset = ctx.native_storage_cbuf_offset[slot];
    if (bank >= ctx.cbufs.size() || !Sirit::ValidId(ctx.cbufs[bank].U32) ||
        !Sirit::ValidId(ctx.uniform_types.U32) || (cbuf_offset & 7U) ||
        cbuf_offset > 65536U - 16U) {
        throw NotImplementedException("Native storage CBUF size view unavailable");
    }
    const Id size_offset{ctx.Const(cbuf_offset / 4U + 2U)};
    const Id size_pointer{ctx.OpAccessChain(ctx.uniform_types.U32, ctx.cbufs[bank].U32,
                                             ctx.u32_zero_value, size_offset)};
    return ctx.OpLoad(ctx.U32[1], size_pointer);
}

[[nodiscard]] Id NativeStorageAccessIndex(EmitContext& ctx, const IR::Value& offset,
                                          u32 element_size, u32 index_offset) {
    const u32 shift{static_cast<u32>(std::countr_zero(element_size))};
    Id index{};
    if (offset.IsImmediate()) {
        index = ctx.Const((offset.U32() >> shift) + index_offset);
    } else {
        index = ctx.Def(offset);
        if (shift != 0) {
            index = ctx.OpShiftRightLogical(ctx.U32[1], index, ctx.Const(shift));
        }
        if (index_offset != 0) {
            index = ctx.OpIAdd(ctx.U32[1], index, ctx.Const(index_offset));
        }
    }
    return index;
}

[[nodiscard]] Id NativeStorageIndexFits(EmitContext& ctx, const IR::Value& binding, Id index,
                                        u32 element_size) {
    const Id size{NativeStorageLiveSize(ctx, binding)};
    const u32 shift{static_cast<u32>(std::countr_zero(element_size))};
    const Id enough{ctx.OpUGreaterThanEqual(ctx.U1, size, ctx.Const(element_size))};
    const Id limit_bytes{ctx.OpISub(ctx.U32[1], size, ctx.Const(element_size))};
    const Id limit_index{shift == 0
                             ? limit_bytes
                             : ctx.OpShiftRightLogical(ctx.U32[1], limit_bytes,
                                                       ctx.Const(shift))};
    const Id fits{ctx.OpULessThanEqual(ctx.U1, index, limit_index)};
    return ctx.OpLogicalAnd(ctx.U1, enough, fits);
}

Id LoadStorage(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset, Id result_type,
               const StorageTypeDefinition& type_def, size_t element_size,
               Id StorageDefinitions::*member_ptr, u32 index_offset = 0) {
    const auto emit_load = [&]() -> Id {
        const Id pointer{StoragePointer(ctx, binding, offset, type_def, element_size, member_ptr,
                                        index_offset)};
        return ctx.OpLoad(result_type, pointer);
    };
    if (!NativeComputeStorageGuardActive(ctx)) {
        return emit_load();
    }
    const u32 size{static_cast<u32>(element_size)};
    const Id index{NativeStorageAccessIndex(ctx, offset, size, index_offset)};
    const Id ok{NativeStorageIndexFits(ctx, binding, index, size)};
    const Id then_label{ctx.OpLabel()};
    const Id else_label{ctx.OpLabel()};
    const Id merge_label{ctx.OpLabel()};
    ctx.OpSelectionMerge(merge_label, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(ok, then_label, else_label);
    ctx.AddLabel(then_label);
    const Id value{emit_load()};
    ctx.OpBranch(merge_label);
    ctx.AddLabel(else_label);
    const Id skipped{ctx.ConstantNull(result_type)};
    ctx.OpBranch(merge_label);
    ctx.AddLabel(merge_label);
    return ctx.OpPhi(result_type, value, then_label, skipped, else_label);
}

Id LoadStorage32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                 u32 index_offset = 0) {
    return LoadStorage(ctx, binding, offset, ctx.U32[1], ctx.storage_types.U32, sizeof(u32),
                       &StorageDefinitions::U32, index_offset);
}

void WriteStorage(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset, Id value,
                  const StorageTypeDefinition& type_def, size_t element_size,
                  Id StorageDefinitions::*member_ptr, u32 index_offset = 0) {
    const auto emit_store = [&] {
        const Id pointer{StoragePointer(ctx, binding, offset, type_def, element_size, member_ptr,
                                        index_offset)};
        ctx.OpStore(pointer, value);
    };
    if (!NativeComputeStorageGuardActive(ctx)) {
        emit_store();
        return;
    }
    const u32 size{static_cast<u32>(element_size)};
    const Id index{NativeStorageAccessIndex(ctx, offset, size, index_offset)};
    const Id ok{NativeStorageIndexFits(ctx, binding, index, size)};
    const Id then_label{ctx.OpLabel()};
    const Id merge_label{ctx.OpLabel()};
    ctx.OpSelectionMerge(merge_label, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(ok, then_label, merge_label);
    ctx.AddLabel(then_label);
    emit_store();
    ctx.OpBranch(merge_label);
    ctx.AddLabel(merge_label);
}

void WriteStorage32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset, Id value,
                    u32 index_offset = 0) {
    WriteStorage(ctx, binding, offset, value, ctx.storage_types.U32, sizeof(u32),
                 &StorageDefinitions::U32, index_offset);
}

void WriteStorageByCasLoop(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                           Id value, Id bit_offset, Id bit_count) {
    const auto emit_cas = [&] {
        const Id pointer{StoragePointer(ctx, binding, offset, ctx.storage_types.U32, sizeof(u32),
                                        &StorageDefinitions::U32)};
        ctx.OpFunctionCall(ctx.TypeVoid(), ctx.write_storage_cas_loop_func, pointer, value,
                           bit_offset, bit_count);
    };
    if (!NativeComputeStorageGuardActive(ctx)) {
        emit_cas();
        return;
    }
    const Id index{NativeStorageAccessIndex(ctx, offset, sizeof(u32), 0)};
    const Id ok{NativeStorageIndexFits(ctx, binding, index, sizeof(u32))};
    const Id then_label{ctx.OpLabel()};
    const Id merge_label{ctx.OpLabel()};
    ctx.OpSelectionMerge(merge_label, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(ok, then_label, merge_label);
    ctx.AddLabel(then_label);
    emit_cas();
    ctx.OpBranch(merge_label);
    ctx.AddLabel(merge_label);
}
} // Anonymous namespace

namespace {
/// An 8 or 16-bit global load: the 32-bit word holding it, then its bits at the address's byte.
/// A 16-bit value is assumed not to straddle two words (it is 2-byte aligned).
Id LoadGlobalSmall(EmitContext& ctx, Id address, u32 bits, bool is_signed) {
    if (!ctx.profile.support_int64) {
        LOG_WARNING(Shader_SPIRV, "Int64 not supported, ignoring memory operation");
        return ctx.Const(0u);
    }
    const Id aligned{ctx.OpBitwiseAnd(ctx.U64, address, ctx.Constant(ctx.U64, u64{~u64{3}}))};
    const Id word{ctx.OpFunctionCall(ctx.U32[1], ctx.load_global_func_u32, aligned)};
    const Id byte{ctx.OpUConvert(ctx.U32[1],
                                 ctx.OpBitwiseAnd(ctx.U64, address, ctx.Constant(ctx.U64, u64{3})))};
    const Id offset{ctx.OpShiftLeftLogical(ctx.U32[1], byte, ctx.Const(3u))};
    return is_signed ? ctx.OpBitFieldSExtract(ctx.U32[1], word, offset, ctx.Const(bits))
                     : ctx.OpBitFieldUExtract(ctx.U32[1], word, offset, ctx.Const(bits));
}
} // Anonymous namespace

Id EmitLoadGlobalU8(EmitContext& ctx, Id address) {
    return LoadGlobalSmall(ctx, address, 8, false);
}

Id EmitLoadGlobalS8(EmitContext& ctx, Id address) {
    return LoadGlobalSmall(ctx, address, 8, true);
}

Id EmitLoadGlobalU16(EmitContext& ctx, Id address) {
    return LoadGlobalSmall(ctx, address, 16, false);
}

Id EmitLoadGlobalS16(EmitContext& ctx, Id address) {
    return LoadGlobalSmall(ctx, address, 16, true);
}

Id EmitLoadGlobal32(EmitContext& ctx, Id address) {
    if (ctx.profile.support_int64) {
        return ctx.OpFunctionCall(ctx.U32[1], ctx.load_global_func_u32, address);
    }
    LOG_WARNING(Shader_SPIRV, "Int64 not supported, ignoring memory operation");
    return ctx.Const(0u);
}

Id EmitLoadGlobal64(EmitContext& ctx, Id address) {
    if (ctx.profile.support_int64) {
        return ctx.OpFunctionCall(ctx.U32[2], ctx.load_global_func_u32x2, address);
    }
    LOG_WARNING(Shader_SPIRV, "Int64 not supported, ignoring memory operation");
    return ctx.Const(0u, 0u);
}

Id EmitLoadGlobal128(EmitContext& ctx, Id address) {
    if (ctx.profile.support_int64) {
        return ctx.OpFunctionCall(ctx.U32[4], ctx.load_global_func_u32x4, address);
    }
    LOG_WARNING(Shader_SPIRV, "Int64 not supported, ignoring memory operation");
    return ctx.Const(0u, 0u, 0u, 0u);
}

void EmitWriteGlobalU8(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

void EmitWriteGlobalS8(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

void EmitWriteGlobalU16(EmitContext& ctx, Id address, Id value) {
    if (!ctx.profile.support_int64) {
        throw NotImplementedException("16-bit global store requires 64-bit addresses");
    }
    if (!Sirit::ValidId(ctx.write_global_func_u16)) {
        throw NotImplementedException("No 16-bit storage buffer view for global store");
    }
    ctx.OpFunctionCall(ctx.void_id, ctx.write_global_func_u16, address,
                       ctx.OpUConvert(ctx.U16, value));
}

void EmitWriteGlobalS16(EmitContext&) {
    throw NotImplementedException("SPIR-V Instruction");
}

void EmitWriteGlobal32(EmitContext& ctx, Id address, Id value) {
    if (ctx.profile.support_int64) {
        ctx.OpFunctionCall(ctx.void_id, ctx.write_global_func_u32, address, value);
        return;
    }
    LOG_WARNING(Shader_SPIRV, "Int64 not supported, ignoring memory operation");
}

void EmitWriteGlobal64(EmitContext& ctx, Id address, Id value) {
    if (ctx.profile.support_int64) {
        ctx.OpFunctionCall(ctx.void_id, ctx.write_global_func_u32x2, address, value);
        return;
    }
    LOG_WARNING(Shader_SPIRV, "Int64 not supported, ignoring memory operation");
}

void EmitWriteGlobal128(EmitContext& ctx, Id address, Id value) {
    if (ctx.profile.support_int64) {
        ctx.OpFunctionCall(ctx.void_id, ctx.write_global_func_u32x4, address, value);
        return;
    }
    LOG_WARNING(Shader_SPIRV, "Int64 not supported, ignoring memory operation");
}

Id EmitLoadStorageU8(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset) {
    if (ctx.profile.support_int8 && ctx.profile.support_storage_buffer_8bit &&
        ctx.profile.support_descriptor_aliasing) {
        return ctx.OpUConvert(ctx.U32[1],
                              LoadStorage(ctx, binding, offset, ctx.U8, ctx.storage_types.U8,
                                          sizeof(u8), &StorageDefinitions::U8));
    } else {
        return ctx.OpBitFieldUExtract(ctx.U32[1], LoadStorage32(ctx, binding, offset),
                                      ctx.BitOffset8(offset), ctx.Const(8u));
    }
}

Id EmitLoadStorageS8(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset) {
    if (ctx.profile.support_int8 && ctx.profile.support_storage_buffer_8bit &&
        ctx.profile.support_descriptor_aliasing) {
        return ctx.OpSConvert(ctx.U32[1],
                              LoadStorage(ctx, binding, offset, ctx.S8, ctx.storage_types.S8,
                                          sizeof(s8), &StorageDefinitions::S8));
    } else {
        return ctx.OpBitFieldSExtract(ctx.U32[1], LoadStorage32(ctx, binding, offset),
                                      ctx.BitOffset8(offset), ctx.Const(8u));
    }
}

Id EmitLoadStorageU16(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset) {
    if (ctx.profile.support_int16 && ctx.profile.support_storage_buffer_16bit &&
        ctx.profile.support_descriptor_aliasing) {
        return ctx.OpUConvert(ctx.U32[1],
                              LoadStorage(ctx, binding, offset, ctx.U16, ctx.storage_types.U16,
                                          sizeof(u16), &StorageDefinitions::U16));
    } else {
        return ctx.OpBitFieldUExtract(ctx.U32[1], LoadStorage32(ctx, binding, offset),
                                      ctx.BitOffset16(offset), ctx.Const(16u));
    }
}

Id EmitLoadStorageS16(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset) {
    if (ctx.profile.support_int16 && ctx.profile.support_storage_buffer_16bit &&
        ctx.profile.support_descriptor_aliasing) {
        return ctx.OpSConvert(ctx.U32[1],
                              LoadStorage(ctx, binding, offset, ctx.S16, ctx.storage_types.S16,
                                          sizeof(s16), &StorageDefinitions::S16));
    } else {
        return ctx.OpBitFieldSExtract(ctx.U32[1], LoadStorage32(ctx, binding, offset),
                                      ctx.BitOffset16(offset), ctx.Const(16u));
    }
}

Id EmitLoadStorage32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset) {
    return LoadStorage32(ctx, binding, offset);
}

// Storage bindings are aligned to the device minimum, which can be only 4 bytes on AMD/RADV.
// A U32x2/U32x4 view is therefore exact only when the guest-relative offset is aligned to the
// vector width. Otherwise, use the existing scalar-word path so the access starts at the right word.
// Adapted from Lichii #295 / a4e42548; pinned Eden source remains immutable.
static bool VectorViewIsExact(EmitContext& ctx, const IR::Value& offset, u32 size) {
    if (!ctx.profile.support_descriptor_aliasing) {
        return false;
    }
    if (offset.IsImmediate()) {
        return offset.U32() % size == 0;
    }
    return ctx.profile.min_ssbo_alignment >= size;
}

// Ported from https://github.com/zortos293/Lichii/commit/8ff6f228486bffa0d403e05dd47365e0b6a60da0
static Id LoadStorage32At(EmitContext& ctx, const IR::Value& binding, Id word_index) {
    if (!binding.IsImmediate()) {
        throw NotImplementedException("Dynamic storage buffer indexing");
    }
    const auto emit_load = [&]() -> Id {
        const Id ssbo{ctx.ssbos[binding.U32()].U32};
        const Id pointer{ctx.OpAccessChain(ctx.storage_types.U32.element, ssbo,
                                           ctx.u32_zero_value, word_index)};
        return ctx.OpLoad(ctx.U32[1], pointer);
    };
    if (!NativeComputeStorageGuardActive(ctx)) {
        return emit_load();
    }
    const Id ok{NativeStorageIndexFits(ctx, binding, word_index, sizeof(u32))};
    const Id then_label{ctx.OpLabel()};
    const Id else_label{ctx.OpLabel()};
    const Id merge_label{ctx.OpLabel()};
    ctx.OpSelectionMerge(merge_label, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(ok, then_label, else_label);
    ctx.AddLabel(then_label);
    const Id value{emit_load()};
    ctx.OpBranch(merge_label);
    ctx.AddLabel(else_label);
    const Id skipped{ctx.ConstantNull(ctx.U32[1])};
    ctx.OpBranch(merge_label);
    ctx.AddLabel(merge_label);
    return ctx.OpPhi(ctx.U32[1], value, then_label, skipped, else_label);
}

static void WriteStorage32At(EmitContext& ctx, const IR::Value& binding, Id word_index, Id value) {
    if (!binding.IsImmediate()) {
        throw NotImplementedException("Dynamic storage buffer indexing");
    }
    const auto emit_store = [&] {
        const Id ssbo{ctx.ssbos[binding.U32()].U32};
        const Id pointer{ctx.OpAccessChain(ctx.storage_types.U32.element, ssbo,
                                           ctx.u32_zero_value, word_index)};
        ctx.OpStore(pointer, value);
    };
    if (!NativeComputeStorageGuardActive(ctx)) {
        emit_store();
        return;
    }
    const Id ok{NativeStorageIndexFits(ctx, binding, word_index, sizeof(u32))};
    const Id then_label{ctx.OpLabel()};
    const Id merge_label{ctx.OpLabel()};
    ctx.OpSelectionMerge(merge_label, spv::SelectionControlMask::MaskNone);
    ctx.OpBranchConditional(ok, then_label, merge_label);
    ctx.AddLabel(then_label);
    emit_store();
    ctx.OpBranch(merge_label);
    ctx.AddLabel(merge_label);
}

Id EmitLoadStorage64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset) {
    if (VectorViewIsExact(ctx, offset, sizeof(u32[2]))) {
        return LoadStorage(ctx, binding, offset, ctx.U32[2], ctx.storage_types.U32x2,
                           sizeof(u32[2]), &StorageDefinitions::U32x2);
    } else if (offset.IsImmediate()) {
        return ctx.OpCompositeConstruct(ctx.U32[2], LoadStorage32(ctx, binding, offset, 0),
                                        LoadStorage32(ctx, binding, offset, 1));
    } else {
        const Id base{StorageIndex(ctx, offset, sizeof(u32))};
        const Id w0{LoadStorage32At(ctx, binding, base)};
        const Id w1{LoadStorage32At(ctx, binding, ctx.OpIAdd(ctx.U32[1], base, ctx.Const(1u)))};
        return ctx.OpCompositeConstruct(ctx.U32[2], w0, w1);
    }
}

Id EmitLoadStorage128(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset) {
    if (VectorViewIsExact(ctx, offset, sizeof(u32[4]))) {
        return LoadStorage(ctx, binding, offset, ctx.U32[4], ctx.storage_types.U32x4,
                           sizeof(u32[4]), &StorageDefinitions::U32x4);
    } else if (offset.IsImmediate()) {
        return ctx.OpCompositeConstruct(ctx.U32[4], LoadStorage32(ctx, binding, offset, 0),
                                        LoadStorage32(ctx, binding, offset, 1),
                                        LoadStorage32(ctx, binding, offset, 2),
                                        LoadStorage32(ctx, binding, offset, 3));
    } else {
        const Id base{StorageIndex(ctx, offset, sizeof(u32))};
        const Id w0{LoadStorage32At(ctx, binding, base)};
        const Id w1{LoadStorage32At(ctx, binding, ctx.OpIAdd(ctx.U32[1], base, ctx.Const(1u)))};
        const Id w2{LoadStorage32At(ctx, binding, ctx.OpIAdd(ctx.U32[1], base, ctx.Const(2u)))};
        const Id w3{LoadStorage32At(ctx, binding, ctx.OpIAdd(ctx.U32[1], base, ctx.Const(3u)))};
        return ctx.OpCompositeConstruct(ctx.U32[4], w0, w1, w2, w3);
    }
}

void EmitWriteStorageU8(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                        Id value) {
    if (ctx.profile.support_int8 && ctx.profile.support_storage_buffer_8bit &&
        ctx.profile.support_descriptor_aliasing) {
        WriteStorage(ctx, binding, offset, ctx.OpSConvert(ctx.U8, value), ctx.storage_types.U8,
                     sizeof(u8), &StorageDefinitions::U8);
    } else {
        WriteStorageByCasLoop(ctx, binding, offset, value, ctx.BitOffset8(offset), ctx.Const(8u));
    }
}

void EmitWriteStorageS8(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                        Id value) {
    if (ctx.profile.support_int8 && ctx.profile.support_storage_buffer_8bit &&
        ctx.profile.support_descriptor_aliasing) {
        WriteStorage(ctx, binding, offset, ctx.OpSConvert(ctx.S8, value), ctx.storage_types.S8,
                     sizeof(s8), &StorageDefinitions::S8);
    } else {
        WriteStorageByCasLoop(ctx, binding, offset, value, ctx.BitOffset8(offset), ctx.Const(8u));
    }
}

void EmitWriteStorageU16(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                         Id value) {
    if (ctx.profile.support_int16 && ctx.profile.support_storage_buffer_16bit &&
        ctx.profile.support_descriptor_aliasing) {
        WriteStorage(ctx, binding, offset, ctx.OpSConvert(ctx.U16, value), ctx.storage_types.U16,
                     sizeof(u16), &StorageDefinitions::U16);
    } else {
        WriteStorageByCasLoop(ctx, binding, offset, value, ctx.BitOffset16(offset), ctx.Const(16u));
    }
}

void EmitWriteStorageS16(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                         Id value) {
    if (ctx.profile.support_int16 && ctx.profile.support_storage_buffer_16bit &&
        ctx.profile.support_descriptor_aliasing) {
        WriteStorage(ctx, binding, offset, ctx.OpSConvert(ctx.S16, value), ctx.storage_types.S16,
                     sizeof(s16), &StorageDefinitions::S16);
    } else {
        WriteStorageByCasLoop(ctx, binding, offset, value, ctx.BitOffset16(offset), ctx.Const(16u));
    }
}

void EmitWriteStorage32(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                        Id value) {
    WriteStorage32(ctx, binding, offset, value);
}

void EmitWriteStorage64(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                        Id value) {
    if (VectorViewIsExact(ctx, offset, sizeof(u32[2]))) {
        WriteStorage(ctx, binding, offset, value, ctx.storage_types.U32x2, sizeof(u32[2]),
                     &StorageDefinitions::U32x2);
    } else if (offset.IsImmediate()) {
        for (u32 index = 0; index < 2; ++index) {
            const Id element{ctx.OpCompositeExtract(ctx.U32[1], value, index)};
            WriteStorage32(ctx, binding, offset, element, index);
        }
    } else {
        const Id base{StorageIndex(ctx, offset, sizeof(u32))};
        for (u32 index = 0; index < 2; ++index) {
            const Id element{ctx.OpCompositeExtract(ctx.U32[1], value, index)};
            const Id word_idx{index == 0 ? base
                                         : ctx.OpIAdd(ctx.U32[1], base, ctx.Const(index))};
            WriteStorage32At(ctx, binding, word_idx, element);
        }
    }
}

void EmitWriteStorage128(EmitContext& ctx, const IR::Value& binding, const IR::Value& offset,
                         Id value) {
    if (VectorViewIsExact(ctx, offset, sizeof(u32[4]))) {
        WriteStorage(ctx, binding, offset, value, ctx.storage_types.U32x4, sizeof(u32[4]),
                     &StorageDefinitions::U32x4);
    } else if (offset.IsImmediate()) {
        for (u32 index = 0; index < 4; ++index) {
            const Id element{ctx.OpCompositeExtract(ctx.U32[1], value, index)};
            WriteStorage32(ctx, binding, offset, element, index);
        }
    } else {
        const Id base{StorageIndex(ctx, offset, sizeof(u32))};
        for (u32 index = 0; index < 4; ++index) {
            const Id element{ctx.OpCompositeExtract(ctx.U32[1], value, index)};
            const Id word_idx{index == 0 ? base
                                         : ctx.OpIAdd(ctx.U32[1], base, ctx.Const(index))};
            WriteStorage32At(ctx, binding, word_idx, element);
        }
    }
}

} // namespace Shader::Backend::SPIRV
