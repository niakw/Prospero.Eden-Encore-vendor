// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <exception>
#include <optional>
#include <queue>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "common/container/unordered_map.h"
#include <tuple>
#include <limits>
#include <boost/container/small_vector.hpp>

#include "common/settings.h"
#include "common/scope_exit.h"
#include "shader_recompiler/byte_addressed_image.h"
#include "shader_recompiler/environment.h"
#include "shader_recompiler/frontend/ir/basic_block.h"
#include "shader_recompiler/frontend/ir/ir_emitter.h"
#include "shader_recompiler/host_translate_info.h"
#include "shader_recompiler/ir_opt/passes.h"
#include "shader_recompiler/shader_info.h"

namespace Shader::Optimization {
namespace {
struct TextureInst {
    ConstBufferAddr cbuf;
    IR::Inst* inst;
    IR::Block* block;
};

using TextureInstVector = boost::container::small_vector<TextureInst, 24>;

const IR::Block* ConditionalHeader(const IR::Block* body) {
    const auto predecessors{body->ImmPredecessors()};
    const auto successors{body->ImmSuccessors()};
    if (predecessors.size() != 1 || successors.size() != 1) return nullptr;
    const IR::Block* const header{predecessors[0]};
    const auto targets{header->ImmSuccessors()};
    if (targets.size() != 2 || targets[0] != body || targets[1] != successors[0] ||
        targets[1]->ImmPredecessors().size() != 2 || header->empty() ||
        header->back().GetOpcode() != IR::Opcode::ConditionRef) {
        return nullptr;
    }
    return header;
}

std::pair<IR::Value, bool> Condition(IR::Value value) {
    bool negated{};
    while (const IR::Inst* inst = value.TryInstRecursive()) {
        if (inst->GetOpcode() == IR::Opcode::LogicalNot) negated = !negated;
        else if (inst->GetOpcode() != IR::Opcode::ConditionRef) break;
        value = inst->Arg(0);
    }
    return {value.Resolve(), negated};
}

IR::Value ResolveConditionalPhi(IR::Value value, const IR::Block* block) {
    if (!value.Resolve().IsPhi() || !(block = ConditionalHeader(block))) return value;
    const auto [condition, negated]{Condition(block->back().Arg(0))};
    boost::container::small_vector<const IR::Block*, 16> visited;
    while (value.Resolve().IsPhi() && std::ranges::find(visited, block) == visited.end()) {
        visited.push_back(block);
        const IR::Inst* const phi{value.InstRecursive()};
        const auto predecessors{block->ImmPredecessors()};
        if (predecessors.size() == 1) {
            block = predecessors[0];
            continue;
        }
        if (predecessors.size() != 2 || phi->NumArgs() != 2) break;
        const IR::Block* body{predecessors[0]};
        const IR::Block* header{ConditionalHeader(body)};
        if (header != predecessors[1]) {
            body = predecessors[1];
            header = ConditionalHeader(body);
            if (header != predecessors[0]) break;
        }
        const auto [other_condition, other_negated]{Condition(header->back().Arg(0))};
        if (condition == other_condition && (phi->PhiBlock(0) == header || phi->PhiBlock(0) == body)) {
            const IR::Block* const incoming{negated == other_negated ? body : header};
            value = phi->Arg(phi->PhiBlock(0) == incoming ? 0 : 1);
        }
        block = header;
    }
    return value;
}

// Resolve the exact scalar selected from an explicitly constructed or
// modified vector. Do not let a generic dependency search pick another
// lane's CBUF (or a CompositeInsert's index) as the texture handle.
IR::Value ResolveTextureHandleValue(IR::Value value, const IR::Block* block) {
    for (u32 depth = 0; depth < 64; ++depth) {
        value = ResolveConditionalPhi(value, block).Resolve();
        const IR::Inst* inst = value.TryInstRecursive();
        if (!inst) return value;
        if (inst->GetOpcode() == IR::Opcode::SelectU32) {
            const auto condition = inst->Arg(0).Resolve();
            if (condition.IsImmediate()) {
                value = inst->Arg(condition.U1() ? 1 : 2);
                continue;
            }
            if (inst->Arg(1).Resolve() == inst->Arg(2).Resolve()) {
                value = inst->Arg(1);
                continue;
            }
            return value;
        }
        u32 lanes{};
        IR::Opcode construct{}, insert{};
        switch (inst->GetOpcode()) {
        case IR::Opcode::CompositeExtractU32x2:
            lanes = 2; construct = IR::Opcode::CompositeConstructU32x2;
            insert = IR::Opcode::CompositeInsertU32x2; break;
        case IR::Opcode::CompositeExtractU32x3:
            lanes = 3; construct = IR::Opcode::CompositeConstructU32x3;
            insert = IR::Opcode::CompositeInsertU32x3; break;
        case IR::Opcode::CompositeExtractU32x4:
            lanes = 4; construct = IR::Opcode::CompositeConstructU32x4;
            insert = IR::Opcode::CompositeInsertU32x4; break;
        default: return value;
        }
        const IR::Value element = inst->Arg(1).Resolve();
        if (!element.IsImmediate() || element.U32() >= lanes)
            throw NotImplementedException("Invalid bindless handle vector component");
        const u32 lane = element.U32();
        IR::Value vector = inst->Arg(0);
        bool selected = false;
        for (u32 step = 0; step < 64; ++step) {
            vector = ResolveConditionalPhi(vector, block).Resolve();
            const auto* source = vector.TryInstRecursive();
            if (!source) return value;
            if (source->GetOpcode() == construct) {
                value = source->Arg(lane);
                selected = true;
                break;
            }
            if (source->GetOpcode() != insert) return value;
            // CompositeInsert arguments: original vector, scalar, lane.
            const auto replaced = source->Arg(2).Resolve();
            if (!replaced.IsImmediate() || replaced.U32() >= lanes)
                throw NotImplementedException("Invalid bindless handle vector insertion");
            if (replaced.U32() == lane) {
                value = source->Arg(1);
                selected = true;
                break;
            }
            vector = source->Arg(0);
        }
        if (!selected)
            throw NotImplementedException("Bindless handle vector insertion depth");
    }
    throw NotImplementedException("Bindless handle scalar resolution depth");
}

constexpr u32 DESCRIPTOR_SIZE = 8;
constexpr u32 DESCRIPTOR_SIZE_SHIFT = u32(std::countr_zero(DESCRIPTOR_SIZE));
constexpr u32 DESCRIPTOR_MAX_COUNT = 1024;

struct ScaledTextureIndex {
    IR::Value index;
    u32 shift;
};

// Both SHL and multiplication by a power of two have the same guest
// modulo-32-bit byte-address semantics. Keep the actual byte expression
// for shader indexing, but use one proved stride and SSA index identity
// for reflection, bounds and paired-table admission.
std::optional<ScaledTextureIndex> DecodeScaledTextureIndex(const IR::U32& offset) {
    const auto* inst = offset.TryInstRecursive();
    if (!inst || (inst->GetOpcode() != IR::Opcode::ShiftLeftLogical32 &&
                  inst->GetOpcode() != IR::Opcode::IMul32)) return std::nullopt;
    IR::Value index = inst->Arg(0).Resolve();
    if (inst->GetOpcode() == IR::Opcode::ShiftLeftLogical32) {
        const auto shift = inst->Arg(1).Resolve();
        if (!shift.IsImmediate() || shift.U32() < DESCRIPTOR_SIZE_SHIFT || shift.U32() >= 31)
            return std::nullopt;
        return ScaledTextureIndex{index, shift.U32()};
    }
    if (inst->GetOpcode() != IR::Opcode::IMul32) return std::nullopt;
    auto factor = inst->Arg(1).Resolve();
    if (index.IsImmediate()) std::swap(index, factor);
    if (!factor.IsImmediate() || !std::has_single_bit(factor.U32()))
        return std::nullopt;
    const u32 shift = static_cast<u32>(std::countr_zero(factor.U32()));
    if (shift < DESCRIPTOR_SIZE_SHIFT || shift >= 31) return std::nullopt;
    return ScaledTextureIndex{index, shift};
}

u32 DynamicDescriptorSizeShift(const IR::U32& dynamic_offset) {
    const auto scaled = DecodeScaledTextureIndex(dynamic_offset);
    return scaled ? scaled->shift : DESCRIPTOR_SIZE_SHIFT;
}

u32 DynamicDescriptorCount(u32 base_offset, u32 size_shift, u32 max_descriptors) {
    auto const descriptor_limit = (std::max)(1U, max_descriptors);
    auto const max_cbuf_bytes = 16 * descriptor_limit;
    if (size_shift >= 31 || base_offset >= max_cbuf_bytes)
        return 1;
    auto const stride = 1U << size_shift;
    auto const available = max_cbuf_bytes - base_offset;
    if (available < DESCRIPTOR_SIZE)
        return 1;
    auto const available_count = 1U + (available - DESCRIPTOR_SIZE) / stride;
    return std::min(descriptor_limit, available_count);
}

// The elements a dynamic offset can select below the clamp to the last one: a bit index found by
// FLO (FindUMsb, or 31 minus it for FLO.SH) takes one of 32. Its -1 for no bit set is past any
// count, so it takes the last element as it does in a longer array.
// Upstream Lichii 5e33a765 / #1914.
u32 DynamicDescriptorIndexLimit(const IR::U32& dynamic_offset, u32 size_shift) {
    const auto offset = DecodeScaledTextureIndex(dynamic_offset);
    if (!offset || offset->shift != size_shift) return ~0U;
    const auto is_bit_index = [](const IR::Value& value) {
        const IR::Inst* inst = value.IsImmediate() ? nullptr : value.InstRecursive();
        if (inst && inst->GetOpcode() == IR::Opcode::BitwiseXor32 && inst->Arg(1).IsImmediate() &&
            inst->Arg(1).U32() == 31) {
            inst = inst->Arg(0).IsImmediate() ? nullptr : inst->Arg(0).InstRecursive();
        }
        return inst && (inst->GetOpcode() == IR::Opcode::FindUMsb32 ||
                        inst->GetOpcode() == IR::Opcode::FindSMsb32);
    };
    const IR::Value index = offset->index;
    const IR::Inst* const select = index.IsImmediate() ? nullptr : index.InstRecursive();
    if (select && select->GetOpcode() == IR::Opcode::SelectU32) {
        return is_bit_index(select->Arg(1)) && is_bit_index(select->Arg(2)) ? 32U : ~0U;
    }
    return is_bit_index(index) ? 32U : ~0U;
}

u32 SaturatingSub(u32 lhs, u32 rhs) {
    return lhs > rhs ? lhs - rhs : 0;
}

template <typename T>
[[nodiscard]] u32 StaticDescriptorCount(T const& descriptors) noexcept {
    return std::accumulate(descriptors.cbegin(), descriptors.cend(), 0U, [](auto const& acc, auto const& e) {
        return acc + (e.count <= 1 ? e.count : 0);
    });
}

u32 DynamicSampledTextureCap(const Info& info, const HostTranslateInfo& host_info, u32 dynamic_arrays) {
    auto const sampled_limit = (std::max)(1U, std::min(host_info.max_per_stage_descriptor_sampled_images,
                                                       host_info.max_descriptor_set_sampled_images));
    // A combined image sampler consumes both a sampler and a sampled-image
    // slot. The two limits are independent on Vulkan devices.
    auto const sampler_limit = (std::max)(1U, (std::min)(host_info.max_per_stage_descriptor_samplers,
                                                         host_info.max_descriptor_set_samplers));
    auto const resource_limit = (std::max)(1U, host_info.max_per_stage_resources);
    if (dynamic_arrays > 0) {
        auto const sampler_static_count = StaticDescriptorCount(info.texture_descriptors);
        auto const sampled_static_count = NumDescriptors(info.texture_buffer_descriptors) + sampler_static_count;
        auto const resource_static_count =
            NumDescriptors(info.constant_buffer_descriptors)
            + NumDescriptors(info.storage_buffers_descriptors)
            + sampled_static_count + NumDescriptors(info.image_buffer_descriptors)
            + NumDescriptors(info.image_descriptors);
        auto const sampled_budget = (std::min)(SaturatingSub(sampled_limit, sampled_static_count),
                                               SaturatingSub(sampler_limit, sampler_static_count));
        auto const resource_budget = SaturatingSub(resource_limit, resource_static_count);
        auto const sampled_cap = sampled_budget / dynamic_arrays;
        auto const resource_cap = resource_budget / dynamic_arrays;
        return (std::max)(1U, (std::min)(sampled_cap, resource_cap));
    }
    return (std::min)({DESCRIPTOR_MAX_COUNT, sampled_limit, sampler_limit, resource_limit});
}

IR::Opcode IndexedInstruction(const IR::Inst& inst) {
    switch (inst.GetOpcode()) {
    case IR::Opcode::BindlessImageSampleImplicitLod:
    case IR::Opcode::BoundImageSampleImplicitLod:
        return IR::Opcode::ImageSampleImplicitLod;
    case IR::Opcode::BoundImageSampleExplicitLod:
    case IR::Opcode::BindlessImageSampleExplicitLod:
        return IR::Opcode::ImageSampleExplicitLod;
    case IR::Opcode::BoundImageSampleDrefImplicitLod:
    case IR::Opcode::BindlessImageSampleDrefImplicitLod:
        return IR::Opcode::ImageSampleDrefImplicitLod;
    case IR::Opcode::BoundImageSampleDrefExplicitLod:
    case IR::Opcode::BindlessImageSampleDrefExplicitLod:
        return IR::Opcode::ImageSampleDrefExplicitLod;
    case IR::Opcode::BindlessImageGather:
    case IR::Opcode::BoundImageGather:
        return IR::Opcode::ImageGather;
    case IR::Opcode::BindlessImageGatherDref:
    case IR::Opcode::BoundImageGatherDref:
        return IR::Opcode::ImageGatherDref;
    case IR::Opcode::BindlessImageFetch:
    case IR::Opcode::BoundImageFetch:
        return IR::Opcode::ImageFetch;
    case IR::Opcode::BoundImageQueryDimensions:
    case IR::Opcode::BindlessImageQueryDimensions:
        return IR::Opcode::ImageQueryDimensions;
    case IR::Opcode::BoundImageQueryLod:
    case IR::Opcode::BindlessImageQueryLod:
        return IR::Opcode::ImageQueryLod;
    case IR::Opcode::BoundImageGradient:
    case IR::Opcode::BindlessImageGradient:
        return IR::Opcode::ImageGradient;
    case IR::Opcode::BoundImageRead:
    case IR::Opcode::BindlessImageRead:
        return IR::Opcode::ImageRead;
    case IR::Opcode::BoundImageWrite:
    case IR::Opcode::BindlessImageWrite:
        return IR::Opcode::ImageWrite;
    case IR::Opcode::BoundImageAtomicIAdd32:
    case IR::Opcode::BindlessImageAtomicIAdd32:
        return IR::Opcode::ImageAtomicIAdd32;
    case IR::Opcode::BoundImageAtomicSMin32:
    case IR::Opcode::BindlessImageAtomicSMin32:
        return IR::Opcode::ImageAtomicSMin32;
    case IR::Opcode::BoundImageAtomicUMin32:
    case IR::Opcode::BindlessImageAtomicUMin32:
        return IR::Opcode::ImageAtomicUMin32;
    case IR::Opcode::BoundImageAtomicSMax32:
    case IR::Opcode::BindlessImageAtomicSMax32:
        return IR::Opcode::ImageAtomicSMax32;
    case IR::Opcode::BoundImageAtomicUMax32:
    case IR::Opcode::BindlessImageAtomicUMax32:
        return IR::Opcode::ImageAtomicUMax32;
    case IR::Opcode::BoundImageAtomicInc32:
    case IR::Opcode::BindlessImageAtomicInc32:
        return IR::Opcode::ImageAtomicInc32;
    case IR::Opcode::BoundImageAtomicDec32:
    case IR::Opcode::BindlessImageAtomicDec32:
        return IR::Opcode::ImageAtomicDec32;
    case IR::Opcode::BoundImageAtomicAnd32:
    case IR::Opcode::BindlessImageAtomicAnd32:
        return IR::Opcode::ImageAtomicAnd32;
    case IR::Opcode::BoundImageAtomicOr32:
    case IR::Opcode::BindlessImageAtomicOr32:
        return IR::Opcode::ImageAtomicOr32;
    case IR::Opcode::BoundImageAtomicXor32:
    case IR::Opcode::BindlessImageAtomicXor32:
        return IR::Opcode::ImageAtomicXor32;
    case IR::Opcode::BoundImageAtomicExchange32:
    case IR::Opcode::BindlessImageAtomicExchange32:
        return IR::Opcode::ImageAtomicExchange32;
    default:
        return IR::Opcode::Void;
    }
}

bool IsStorageImageOpcode(IR::Opcode opcode) {
    switch (opcode) {
    case IR::Opcode::ImageRead:
    case IR::Opcode::ImageAtomicIAdd32:
    case IR::Opcode::ImageAtomicSMin32:
    case IR::Opcode::ImageAtomicUMin32:
    case IR::Opcode::ImageAtomicSMax32:
    case IR::Opcode::ImageAtomicUMax32:
    case IR::Opcode::ImageAtomicInc32:
    case IR::Opcode::ImageAtomicDec32:
    case IR::Opcode::ImageAtomicAnd32:
    case IR::Opcode::ImageAtomicOr32:
    case IR::Opcode::ImageAtomicXor32:
    case IR::Opcode::ImageAtomicExchange32:
    case IR::Opcode::ImageWrite:
        return true;
    default:
        return false;
    }
}

static inline TextureType ReadTextureTypeCached(Environment& env, const ConstBufferAddr& cbuf);

// Resolve the same type in the budget pass and in descriptor reflection.
// A dimension query carries no reliable texture type until its TIC is read.
TextureType ResolvedTextureType(Environment& env, const TextureInst& texture_inst,
                                IR::Opcode opcode) {
    const auto type = texture_inst.inst->Flags<IR::TextureInstInfo>().type.Value();
    if (opcode == IR::Opcode::ImageQueryDimensions) {
        return ReadTextureTypeCached(env, texture_inst.cbuf);
    }
    if (opcode == IR::Opcode::ImageFetch && type == TextureType::Color1D &&
        texture_inst.cbuf.handle_program == ~0U &&
        ReadTextureTypeCached(env, texture_inst.cbuf) == TextureType::Buffer) {
        return TextureType::Buffer;
    }
    return type;
}

u32 DynamicSampledTextureArrayCount(Environment& env, const TextureInstVector& to_replace) {
    // Count DISTINCT sampled descriptor arrays, not shader sample instructions.
    // Descriptors::Add(TextureDescriptor) merges repeated uses of an identical
    // array. Counting each instruction used to divide the descriptor budget by
    // the number of samples, then clamp valid dynamic indices to a wrong slot.
    // Mirror that descriptor identity, excluding the flags Add combines with OR.
    using ArrayKey = std::array<u32, 16>;
    boost::container::small_vector<ArrayKey, 16> arrays;
    for (const TextureInst& inst : to_replace) {
        const auto opcode = IndexedInstruction(*inst.inst);
        if (inst.cbuf.count <= 1 || IsStorageImageOpcode(opcode)) {
            continue;
        }
        auto flags{inst.inst->Flags<IR::TextureInstInfo>()};
        flags.type.Assign(ResolvedTextureType(env, inst, opcode));
        if (flags.type == TextureType::Buffer) {
            continue;
        }
        const auto& cbuf = inst.cbuf;
        const ArrayKey key{
            static_cast<u32>(flags.type.Value()), flags.is_depth != 0 ? 1U : 0U,
            cbuf.has_secondary ? 1U : 0U, cbuf.index, cbuf.offset, cbuf.shift_left,
            cbuf.secondary_index, cbuf.secondary_offset, cbuf.secondary_shift_left,
            cbuf.count, DynamicDescriptorSizeShift(cbuf.dynamic_offset),
            cbuf.secondary_is_dynamic ? 1U : 0U, cbuf.primary_mask, cbuf.secondary_mask, cbuf.literal_bits,
            cbuf.handle_program,
        };
        if (std::ranges::find(arrays, key) == arrays.end()) {
            arrays.push_back(key);
        }
    }
    return static_cast<u32>(arrays.size());
}

bool IsBindless(const IR::Inst& inst) {
    switch (inst.GetOpcode()) {
    case IR::Opcode::BindlessImageSampleImplicitLod:
    case IR::Opcode::BindlessImageSampleExplicitLod:
    case IR::Opcode::BindlessImageSampleDrefImplicitLod:
    case IR::Opcode::BindlessImageSampleDrefExplicitLod:
    case IR::Opcode::BindlessImageGather:
    case IR::Opcode::BindlessImageGatherDref:
    case IR::Opcode::BindlessImageFetch:
    case IR::Opcode::BindlessImageQueryDimensions:
    case IR::Opcode::BindlessImageQueryLod:
    case IR::Opcode::BindlessImageGradient:
    case IR::Opcode::BindlessImageRead:
    case IR::Opcode::BindlessImageWrite:
    case IR::Opcode::BindlessImageAtomicIAdd32:
    case IR::Opcode::BindlessImageAtomicSMin32:
    case IR::Opcode::BindlessImageAtomicUMin32:
    case IR::Opcode::BindlessImageAtomicSMax32:
    case IR::Opcode::BindlessImageAtomicUMax32:
    case IR::Opcode::BindlessImageAtomicInc32:
    case IR::Opcode::BindlessImageAtomicDec32:
    case IR::Opcode::BindlessImageAtomicAnd32:
    case IR::Opcode::BindlessImageAtomicOr32:
    case IR::Opcode::BindlessImageAtomicXor32:
    case IR::Opcode::BindlessImageAtomicExchange32:
        return true;
    case IR::Opcode::BoundImageSampleImplicitLod:
    case IR::Opcode::BoundImageSampleExplicitLod:
    case IR::Opcode::BoundImageSampleDrefImplicitLod:
    case IR::Opcode::BoundImageSampleDrefExplicitLod:
    case IR::Opcode::BoundImageGather:
    case IR::Opcode::BoundImageGatherDref:
    case IR::Opcode::BoundImageFetch:
    case IR::Opcode::BoundImageQueryDimensions:
    case IR::Opcode::BoundImageQueryLod:
    case IR::Opcode::BoundImageGradient:
    case IR::Opcode::BoundImageRead:
    case IR::Opcode::BoundImageWrite:
    case IR::Opcode::BoundImageAtomicIAdd32:
    case IR::Opcode::BoundImageAtomicSMin32:
    case IR::Opcode::BoundImageAtomicUMin32:
    case IR::Opcode::BoundImageAtomicSMax32:
    case IR::Opcode::BoundImageAtomicUMax32:
    case IR::Opcode::BoundImageAtomicInc32:
    case IR::Opcode::BoundImageAtomicDec32:
    case IR::Opcode::BoundImageAtomicAnd32:
    case IR::Opcode::BoundImageAtomicOr32:
    case IR::Opcode::BoundImageAtomicXor32:
    case IR::Opcode::BoundImageAtomicExchange32:
        return false;
    default:
        throw InvalidArgument("Invalid opcode {}", inst.GetOpcode());
    }
}

bool IsTextureInstruction(const IR::Inst& inst) {
    return IndexedInstruction(inst) != IR::Opcode::Void;
}
// Per-pass caches

static inline u32 ReadCbufCached(Environment& env, u32 index, u32 offset) {
    const CbufWordKey k{index, offset};
    if (auto it = env.cbuf_word_cache.find(k); it != env.cbuf_word_cache.end())
        return it->second;
    const u32 v = env.ReadCbufValue(index, offset);
    env.cbuf_word_cache.emplace(k, v);
    return v;
}

static inline bool IsAttributeHandle(const ConstBufferAddr& cbuf) {
    return cbuf.index == ATTRIBUTE_HANDLE_CBUF_INDEX;
}

static inline u32 GetTextureHandleCached(Environment& env, const ConstBufferAddr& cbuf) {
    if (cbuf.index == IMMEDIATE_HANDLE_CBUF_INDEX) return cbuf.offset;
    if (cbuf.handle_program != ~0U) {
        throw NotImplementedException("Texture handle is unknown for a draw-time handle program");
    }
    const HandleKey hk{cbuf.index, cbuf.offset, cbuf.shift_left, cbuf.secondary_index,
                       cbuf.secondary_offset, cbuf.secondary_shift_left, cbuf.count,
                       cbuf.has_secondary, cbuf.primary_mask, cbuf.secondary_mask, cbuf.literal_bits};
    if (auto it = env.handle_cache.find(hk); it != env.handle_cache.end())
        return it->second;
    const u32 lhs = TransformTextureHandleWord(ReadCbufCached(env, cbuf.index, cbuf.offset),
                                               cbuf.primary_mask, cbuf.shift_left);
    const u32 rhs = cbuf.has_secondary
        ? TransformTextureHandleWord(ReadCbufCached(env, cbuf.secondary_index, cbuf.secondary_offset),
                                     cbuf.secondary_mask, cbuf.secondary_shift_left)
        : 0U;
    const u32 handle = lhs | rhs | cbuf.literal_bits;
    env.handle_cache.emplace(hk, handle);
    return handle;
}

// Cached variants of existing helpers
static inline TextureType ReadTextureTypeCached(Environment& env, const ConstBufferAddr& cbuf) {
    if (IsAttributeHandle(cbuf)) {
        return TextureType::Color2D;
    }
    if (cbuf.handle_program != ~0U) {
        throw NotImplementedException("Texture type is unknown for a draw-time handle program");
    }
    return env.ReadTextureType(GetTextureHandleCached(env, cbuf));
}
static inline TexturePixelFormat ReadTexturePixelFormatCached(Environment& env,
                                                                const ConstBufferAddr& cbuf) {
    if (IsAttributeHandle(cbuf)) {
        return TexturePixelFormat::A8B8G8R8_UNORM;
    }
    if (cbuf.handle_program != ~0U) {
        throw NotImplementedException("Texture pixel format is unknown for a draw-time handle program");
    }
    return env.ReadTexturePixelFormat(GetTextureHandleCached(env, cbuf));
}

std::optional<ConstBufferAddr> Track(const IR::Value& value, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block);
static inline std::optional<ConstBufferAddr> TrackCached(const IR::Value& v, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {
    const IR::Value resolved = ResolveTextureHandleValue(v, block);
    if (const IR::Inst* key = resolved.TryInstRecursive()) {
        if (auto it = env.track_cache.find(key); it != env.track_cache.end()) {
            if (!it->second)
                throw NotImplementedException("Cyclic bindless handle expression");
            return it->second;
        }
        if (env.track_misses.find(key) != env.track_misses.end()) {
            return std::nullopt;
        }
        // Each BFS has its own visited set, but the mask/OR/shift visitors
        // recursively start new searches. A shared active-path marker is
        // necessary for loop-carried Phi values. Limit acyclic nesting too.
        constexpr u32 max_tracking_depth = 128;
        if (env.track_depth >= max_tracking_depth)
            throw NotImplementedException("Bindless handle tracking depth");
        env.track_cache.emplace(key, std::nullopt);
        ++env.track_depth;
        SCOPE_EXIT {
            --env.track_depth;
            // Remove only an unfinished marker left by an exception. A
            // completed answer, found or not, stays cached for the block so
            // repeated searches do not redo the work below this value.
            const auto it = env.track_cache.find(key);
            if (it != env.track_cache.end() && !it->second)
                env.track_cache.erase(key);
        };
        auto found = Track(resolved, env, host_info, block);
        if (found) {
            env.track_cache.find(key)->second = *found;
        } else {
            const auto it = env.track_cache.find(key);
            if (it != env.track_cache.end() && !it->second)
                env.track_cache.erase(it);
            env.track_misses.insert(key);
        }
        return found;
    }
    return Track(resolved, env, host_info, block);
}

std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block);

ConstBufferAddr LiteralHandle(u32 raw) {
    return ConstBufferAddr{
        .index = IMMEDIATE_HANDLE_CBUF_INDEX,
        .offset = raw,
        .shift_left = 0,
        .secondary_index = 0,
        .secondary_offset = 0,
        .secondary_shift_left = 0,
        .dynamic_offset = {},
        .count = 1,
        .has_secondary = false,
    };
}

std::optional<ConstBufferAddr> Track(const IR::Value& value, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {
    const auto resolved = ResolveTextureHandleValue(value, block);
    if (resolved.IsImmediate() && resolved.Type() == IR::Type::U32)
        return LiteralHandle(resolved.U32());
    // Never descend into the operands of an unmodelled operation: its
    // operands describe inputs (or an address), not the value it returned.
    // TryGetConstBuffer throws for every operation it does not model, so an
    // unsupported handle reaches MakeInst's draw-time program fallback or is
    // rejected there instead of publishing an unrelated CBUF word.
    const IR::Inst* const inst{resolved.TryInstRecursive()};
    if (!inst) return std::nullopt;
    return TryGetConstBuffer(inst, env, host_info, block);
}

std::optional<u32> TryGetConstant(IR::Value& value, Environment& env) {
    const IR::Inst* inst = value.InstRecursive();
    if (inst->GetOpcode() != IR::Opcode::GetCbufU32) {
        return std::nullopt;
    }
    const IR::Value index{inst->Arg(0)};
    const IR::Value offset{inst->Arg(1)};
    if (!index.IsImmediate()) {
        return std::nullopt;
    }
    if (!offset.IsImmediate()) {
        return std::nullopt;
    }
    const auto index_number = index.U32();
    if (index_number != 1) {
        return std::nullopt;
    }
    const auto offset_number = offset.U32();
    return ReadCbufCached(env, index_number, offset_number);
}

// A single descriptor-array index can represent two CBUF tables only when
// both use the same SSA element and an explicit, identical byte stride.
// Do not infer this relation from equal descriptor counts.
bool SameDynamicTextureIndex(const IR::U32& lhs, const IR::U32& rhs) {
    const auto a = DecodeScaledTextureIndex(lhs);
    const auto b = DecodeScaledTextureIndex(rhs);
    return a && b && a->shift == b->shift && a->index == b->index;
}

bool SameHandleDynamicOffset(const IR::U32& a, const IR::U32& b) {
    if (a.IsEmpty() || b.IsEmpty()) return a.IsEmpty() && b.IsEmpty();
    return a.Resolve() == b.Resolve() || SameDynamicTextureIndex(a, b);
}

bool SameHandlePrimarySource(const ConstBufferAddr& a, const ConstBufferAddr& b) {
    return a.index == b.index && a.offset == b.offset && a.shift_left == b.shift_left &&
           SameHandleDynamicOffset(a.dynamic_offset, b.dynamic_offset);
}

// Descriptor handles are modulo-32-bit words. Bits shifted out of that word,
// or already forced to one by the same literal, cannot distinguish two
// otherwise identical CBUF expressions. The actual *source bit* must still
// match: (x & 1) << 1 is NOT equivalent to (x & 2).
bool SameEffectiveHandleTerm(u32 mask_a, u32 shift_a,
                             u32 mask_b, u32 shift_b, u32 literal_bits) {
    const u32 lhs = TransformTextureHandleWord(~0U, mask_a, shift_a) & ~literal_bits;
    const u32 rhs = TransformTextureHandleWord(~0U, mask_b, shift_b) & ~literal_bits;
    // Distinct shifts can only be equivalent for every input word when
    // neither contributes any live bit. Otherwise the source bit differs.
    return lhs == rhs && (lhs == 0 || shift_a == shift_b);
}


std::optional<u32> ConstantTextureHandleValue(const ConstBufferAddr& addr) {
    // When every source bit is masked out (or forced to one), the handle
    // no longer depends on the originating CBUF, array index, or table
    // extent. Do not equate any still-live source words from different
    // banks: that needs Lichii's full draw-time handle program.
    if (addr.index == IMMEDIATE_HANDLE_CBUF_INDEX)
        return addr.offset;
    const u32 primary = TransformTextureHandleWord(~0U, addr.primary_mask,
                                                   addr.shift_left);
    const u32 secondary = addr.has_secondary
        ? TransformTextureHandleWord(~0U, addr.secondary_mask,
                                     addr.secondary_shift_left)
        : 0U;
    if (((primary | secondary) & ~addr.literal_bits) != 0)
        return std::nullopt;
    return addr.literal_bits;
}

bool SameHandleExpression(const ConstBufferAddr& a, const ConstBufferAddr& b) {
    const auto lhs_constant = ConstantTextureHandleValue(a);
    const auto rhs_constant = ConstantTextureHandleValue(b);
    if (lhs_constant || rhs_constant)
        return lhs_constant && rhs_constant && *lhs_constant == *rhs_constant;
    // Do not infer identity from a currently cached descriptor value. Both
    // branches must read the exact same guest words and dynamic array index.
    if (a.handle_program != b.handle_program ||
        a.index != b.index || a.offset != b.offset ||
        !SameHandleDynamicOffset(a.dynamic_offset, b.dynamic_offset) ||
        a.count != b.count || a.literal_bits != b.literal_bits ||
        a.has_secondary != b.has_secondary ||
        !SameEffectiveHandleTerm(a.primary_mask, a.shift_left,
                                 b.primary_mask, b.shift_left, a.literal_bits)) {
        return false;
    }
    return !a.has_secondary ||
           (a.secondary_index == b.secondary_index &&
            a.secondary_offset == b.secondary_offset &&
            a.secondary_is_dynamic == b.secondary_is_dynamic &&
            SameEffectiveHandleTerm(a.secondary_mask, a.secondary_shift_left,
                                    b.secondary_mask, b.secondary_shift_left, a.literal_bits));
}

// Avoid reflecting a dead CBUF as a live texture source after an exact
// equality/ordered-choice proof. Preserve all live banks, dynamic indices,
// source masks and descriptor extents unchanged.
ConstBufferAddr CanonicalizeConstantHandle(ConstBufferAddr addr) {
    if (const auto raw = ConstantTextureHandleValue(addr))
        return LiteralHandle(*raw);
    return addr;
}

// Remove the variable contribution of positions already forced to one.
// XOR can then be reduced exactly when it does not invert a variable bit.
void RemoveForcedHandleBits(ConstBufferAddr& addr) {
    AppendTextureHandleMask(addr.primary_mask, addr.shift_left, ~addr.literal_bits);
    if (addr.has_secondary) {
        AppendTextureHandleMask(addr.secondary_mask, addr.secondary_shift_left, ~addr.literal_bits);
    }
}

u32 VariableHandleBits(const ConstBufferAddr& addr) {
    const u32 primary = TransformTextureHandleWord(~0U, addr.primary_mask, addr.shift_left);
    const u32 secondary = addr.has_secondary
        ? TransformTextureHandleWord(~0U, addr.secondary_mask, addr.secondary_shift_left) : 0U;
    return primary | secondary;
}

// Exact reflected-handle ranges, ordered as unsigned or signed guest words.
std::optional<bool> ChooseOrderedHandle(u32 lhs_fixed, u32 lhs_variable, u32 rhs_fixed,
                                       u32 rhs_variable, bool minimum, bool signed_order) {
    const auto bounds = [signed_order](u32 fixed, u32 variable) {
        variable &= ~fixed;
        const u32 bias = signed_order ? 0x80000000U : 0U;
        const u32 low = (fixed ^ bias) & ~variable;
        return std::pair{low, low | variable};
    };
    const auto lhs = bounds(lhs_fixed, lhs_variable);
    const auto rhs = bounds(rhs_fixed, rhs_variable);
    if (minimum ? lhs.second <= rhs.first : lhs.first >= rhs.second) return true;
    if (minimum ? rhs.second <= lhs.first : rhs.first >= lhs.second) return false;
    return std::nullopt;
}

// If a masked/shifted pair no longer contributes one of its words, it
// must not require that word's CBUF or a separate sampler binding.
// Keep the original index/stride only when the surviving term uses it.
ConstBufferAddr PruneDeadHandlePair(ConstBufferAddr addr) {
    if (!addr.has_secondary || addr.handle_program != ~0U) return addr;
    const u32 primary = TransformTextureHandleWord(~0U, addr.primary_mask, addr.shift_left)
                      & ~addr.literal_bits;
    const u32 secondary = TransformTextureHandleWord(~0U, addr.secondary_mask,
                                                     addr.secondary_shift_left)
                        & ~addr.literal_bits;
    if (primary && secondary) return addr;
    if (!primary && !secondary) return LiteralHandle(addr.literal_bits);
    if (!primary) {
        addr.index = addr.secondary_index;
        addr.offset = addr.secondary_offset;
        addr.shift_left = addr.secondary_shift_left;
        addr.primary_mask = addr.secondary_mask;
        if (!addr.secondary_is_dynamic) {
            addr.dynamic_offset = {};
            addr.count = 1;
        }
    }
    addr.has_secondary = false;
    addr.secondary_is_dynamic = false;
    addr.secondary_index = 0;
    addr.secondary_offset = 0;
    addr.secondary_shift_left = 0;
    addr.secondary_mask = ~0U;
    return addr;
}

// Repeated reads of the same word with the same shift can share one
// reflected term: (word & a) | (word & b) == word & (a | b).
// Keep the original table/stride and merge only identical source words.
std::optional<ConstBufferAddr> MergeRepeatedHandleWords(ConstBufferAddr lhs, ConstBufferAddr rhs) {
    if (!lhs.has_secondary && rhs.has_secondary) std::swap(lhs, rhs);
    const auto merge = [&](u32 index, u32 offset, u32 shift, u32 mask,
                           const IR::U32& dynamic_offset, u32 count) {
        if (lhs.index == index && lhs.offset == offset && lhs.shift_left == shift &&
            SameHandleDynamicOffset(lhs.dynamic_offset, dynamic_offset)) {
            lhs.primary_mask |= mask;
            if (!dynamic_offset.IsEmpty()) lhs.count = (std::min)(lhs.count, count);
            return true;
        }
        if (lhs.has_secondary && lhs.secondary_index == index &&
            lhs.secondary_offset == offset && lhs.secondary_shift_left == shift &&
            SameHandleDynamicOffset(lhs.secondary_is_dynamic ? lhs.dynamic_offset : IR::U32{}, dynamic_offset)) {
            lhs.secondary_mask |= mask;
            if (!dynamic_offset.IsEmpty()) lhs.count = (std::min)(lhs.count, count);
            return true;
        }
        return false;
    };
    if (!merge(rhs.index, rhs.offset, rhs.shift_left, rhs.primary_mask,
               rhs.dynamic_offset, rhs.count)) return std::nullopt;
    if (rhs.has_secondary &&
        !merge(rhs.secondary_index, rhs.secondary_offset, rhs.secondary_shift_left,
               rhs.secondary_mask, rhs.secondary_is_dynamic ? rhs.dynamic_offset : IR::U32{},
               rhs.count)) return std::nullopt;
    lhs.literal_bits |= rhs.literal_bits;
    return lhs;
}

// Keep the same descriptor algebra for OR, XOR's disjoint terms and
// constant-position bit-field insertion. Callers must resolve both inputs.
std::optional<ConstBufferAddr> CombineHandleOr(std::optional<ConstBufferAddr> lhs,
                                               std::optional<ConstBufferAddr> rhs) {
    if (!lhs || !rhs)
        throw NotImplementedException("Unresolved bindless handle binary operand");
    // Pruning a pair may leave an all-masked single CBUF. Fold that exact
    // constant BEFORE constructing another pair: otherwise a dead word can
    // constrain the array count, consume a sampler binding and make an
    // equivalent Phi arm appear distinct. This never evaluates live CBUF data.
    lhs = CanonicalizeConstantHandle(PruneDeadHandlePair(*lhs));
    rhs = CanonicalizeConstantHandle(PruneDeadHandlePair(*rhs));
    // A literal OR is not a second CBUF or a sampler read. Preserve
    // the constant bits even when the other operand is a full pair.
    if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) {
        if (rhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)
            return LiteralHandle(lhs->offset | rhs->offset);
        rhs->literal_bits |= lhs->offset;
        return rhs;
    }
    if (rhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) {
        lhs->literal_bits |= rhs->offset;
        return lhs;
    }
    if (auto merged = MergeRepeatedHandleWords(*lhs, *rhs)) return merged;
    if (lhs->has_secondary || rhs->has_secondary) {
        // The legacy descriptor has exactly two source words. A BFS
        // fallback would silently keep only part of this expression.
        throw NotImplementedException("More than two distinct bindless handle terms");
    }
    // Count may already be clamped to one. The IR offset, not count,
    // determines whether a source is dynamic.
    const bool lhs_dynamic = !lhs->dynamic_offset.IsEmpty();
    const bool rhs_dynamic = !rhs->dynamic_offset.IsEmpty();
    const bool both_dynamic = lhs_dynamic && rhs_dynamic;
    if (both_dynamic && !SameDynamicTextureIndex(lhs->dynamic_offset, rhs->dynamic_offset)) {
        // BFS must not discard one of two independently indexed words.
        throw NotImplementedException("Independent dynamic texture handle tables");
    }
    // Commutative OR of two shared-index tables must have a stable
    // descriptor identity even if the guest swaps its operands.
    if ((!lhs_dynamic && rhs_dynamic) ||
        (both_dynamic && std::tie(lhs->index, lhs->offset, lhs->shift_left, lhs->primary_mask) >
                             std::tie(rhs->index, rhs->offset, rhs->shift_left, rhs->primary_mask)) ||
        // Fixed CBUF words must also have a *total* order. The old
        // (lhs shift != 0 || lhs bank > rhs bank || lhs offset > rhs offset)
        // rule could swap BOTH A|B and B|A, leaving opposite Phi arms
        // with different descriptor identities despite identical guest bits.
        (!lhs_dynamic && !rhs_dynamic &&
         std::tie(lhs->shift_left, lhs->index, lhs->offset, lhs->primary_mask) >
         std::tie(rhs->shift_left, rhs->index, rhs->offset, rhs->primary_mask))) {
        std::swap(lhs, rhs);
    }
    return ConstBufferAddr{
        .index = lhs->index,
        .offset = lhs->offset,
        .shift_left = lhs->shift_left,
        .secondary_index = rhs->index,
        .secondary_offset = rhs->offset,
        .secondary_shift_left = rhs->shift_left,
        .dynamic_offset = lhs->dynamic_offset,
        .count = both_dynamic ? (std::min)(lhs->count, rhs->count) : lhs->count,
        .has_secondary = true,
        .secondary_is_dynamic = both_dynamic,
        .primary_mask = lhs->primary_mask,
        .secondary_mask = rhs->primary_mask,
        .literal_bits = lhs->literal_bits | rhs->literal_bits,
    };
}

ConstBufferAddr MaskExactHandle(ConstBufferAddr addr, u32 mask) {
    if (addr.index == IMMEDIATE_HANDLE_CBUF_INDEX)
        return LiteralHandle(addr.offset & mask);
    addr.literal_bits &= mask;
    AppendTextureHandleMask(addr.primary_mask, addr.shift_left, mask);
    if (addr.has_secondary)
        AppendTextureHandleMask(addr.secondary_mask, addr.secondary_shift_left, mask);
    if (VariableHandleBits(addr) == 0)
        return LiteralHandle(addr.literal_bits);
    return PruneDeadHandlePair(addr);
}

ConstBufferAddr ShiftExactHandle(ConstBufferAddr addr, u32 amount, bool right) {
    if (amount >= 32) return LiteralHandle(0);
    const auto shift = [&](u32 word) { return right ? word >> amount : word << amount; };
    if (addr.index == IMMEDIATE_HANDLE_CBUF_INDEX)
        return LiteralHandle(shift(addr.offset));
    addr.literal_bits = shift(addr.literal_bits);
    AppendTextureHandleShift(addr.primary_mask, addr.shift_left, amount, right);
    if (addr.has_secondary)
        AppendTextureHandleShift(addr.secondary_mask, addr.secondary_shift_left, amount, right);
    if (VariableHandleBits(addr) == 0)
        return LiteralHandle(addr.literal_bits);
    return PruneDeadHandlePair(addr);
}

// Decompose an OR-pair into its actual variable words. A fixed secondary
// must not inherit the primary's dynamic index when used alone.
ConstBufferAddr SingleHandleTerm(ConstBufferAddr addr, bool secondary) {
    addr.literal_bits = 0;
    if (secondary) {
        addr.index = addr.secondary_index;
        addr.offset = addr.secondary_offset;
        addr.shift_left = addr.secondary_shift_left;
        addr.primary_mask = addr.secondary_mask;
        if (!addr.secondary_is_dynamic) {
            addr.dynamic_offset = {};
            addr.count = 1;
        }
    }
    addr.has_secondary = false;
    addr.secondary_is_dynamic = false;
    addr.secondary_index = 0;
    addr.secondary_offset = 0;
    addr.secondary_shift_left = 0;
    addr.secondary_mask = ~0U;
    return addr;
}

// Distribute AND over both reflected OR expressions. At an overlapping
// variable position only an identical source bit can be represented as
// one masked word (x & x == x). Distinct variable bits need a program.
// Keep literal intersections and the variable/constant cross-terms too.
std::optional<ConstBufferAddr> IntersectHandleExpressions(ConstBufferAddr lhs,
                                                          ConstBufferAddr rhs) {
    if (lhs.index == IMMEDIATE_HANDLE_CBUF_INDEX)
        return MaskExactHandle(rhs, lhs.offset);
    if (rhs.index == IMMEDIATE_HANDLE_CBUF_INDEX)
        return MaskExactHandle(lhs, rhs.offset);
    if (SameHandleExpression(lhs, rhs)) return CanonicalizeConstantHandle(lhs);
    RemoveForcedHandleBits(lhs);
    RemoveForcedHandleBits(rhs);
    std::array<ConstBufferAddr, 2> left{SingleHandleTerm(lhs, false), SingleHandleTerm(lhs, true)};
    std::array<ConstBufferAddr, 2> right{SingleHandleTerm(rhs, false), SingleHandleTerm(rhs, true)};
    // Prove all variable intersections before combining any terms. The
    // legacy specialized CBUF mask may still handle an unproved pair.
    for (u32 a = 0; a < (lhs.has_secondary ? 2U : 1U); ++a) {
        for (u32 b = 0; b < (rhs.has_secondary ? 2U : 1U); ++b) {
            if (!(VariableHandleBits(left[a]) & VariableHandleBits(right[b]))) continue;
            if (!SameHandlePrimarySource(left[a], right[b]) || left[a].count != right[b].count)
                return std::nullopt;
        }
    }
    auto result = CombineHandleOr(MaskExactHandle(lhs, rhs.literal_bits),
                                  MaskExactHandle(rhs, lhs.literal_bits));
    for (u32 a = 0; a < (lhs.has_secondary ? 2U : 1U); ++a) {
        for (u32 b = 0; b < (rhs.has_secondary ? 2U : 1U); ++b) {
            const u32 overlap = VariableHandleBits(left[a]) & VariableHandleBits(right[b]);
            if (overlap)
                result = CombineHandleOr(result, MaskExactHandle(left[a], overlap));
        }
    }
    return result;
}

constexpr u32 HandleFieldMask(u32 width) {
    return width >= 32 ? ~0U : (1U << width) - 1U;
}

// A loop Phi can preserve a texture handle through SSA aliases and exact
// integer identities. Ignore only backedges proved to carry the Phi unchanged:
// OR/XOR/ADD 0, SUB 0 (rhs), AND all-ones, MUL 1, or any 32-bit shift by 0.
// Non-neutral operations
// can change the descriptor in later iterations and MUST still be rejected.
// This is narrower than Lichii's general dynamic handle-program evaluator.
// A Select's arms may be distinct SSA aliases of the SAME loop Phi.
// The existing bounded identity-only walker is defined below.
const IR::Inst* SkipMaskedPhiIdentityAlias(IR::Value value);
bool IsUnchangedPhiBackedge(IR::Value incoming, const IR::Inst* phi) {
    boost::container::small_vector<const IR::Inst*, 16> visited;
    for (u32 depth = 0; depth < 16; ++depth) {
        const IR::Inst* const source = incoming.TryInstRecursive();
        if (source == phi) return true;
        if (!source || std::ranges::find(visited, source) != visited.end()) return false;
        visited.push_back(source);
        const auto follow_neutral_binary = [&](u32 neutral) {
            const IR::Value lhs = source->Arg(0).Resolve();
            const IR::Value rhs = source->Arg(1).Resolve();
            if (lhs.IsImmediate() && lhs.Type() == IR::Type::U32 &&
                lhs.U32() == neutral) {
                incoming = rhs;
                return true;
            }
            if (rhs.IsImmediate() && rhs.Type() == IR::Type::U32 &&
                rhs.U32() == neutral) {
                incoming = lhs;
                return true;
            }
            return false;
        };
        switch (source->GetOpcode()) {
        case IR::Opcode::Identity:
        case IR::Opcode::ConditionRef:
            incoming = source->Arg(0);
            break;
        case IR::Opcode::BitwiseOr32:
        case IR::Opcode::BitwiseAnd32: {
            // x | x == x and x & x == x for every 32-bit handle. The
            // two operands must BOTH be aliases of this very Phi; a
            // different Phi or an unresolved alias is never sufficient.
            if (SkipMaskedPhiIdentityAlias(source->Arg(0)) == phi &&
                SkipMaskedPhiIdentityAlias(source->Arg(1)) == phi) {
                incoming = source->Arg(0);
                break;
            }
            const u32 neutral = source->GetOpcode() == IR::Opcode::BitwiseOr32
                                    ? 0U : ~u32{0};
            if (!follow_neutral_binary(neutral)) return false;
            break;
        }
        case IR::Opcode::UMin32:
        case IR::Opcode::UMax32:
        case IR::Opcode::SMin32:
        case IR::Opcode::SMax32: {
            // Ordered min/max also preserve an identical loop value, and an
            // immediate neutral bound preserves every 32-bit word:
            // UMin(~0), UMax(0), SMin(INT_MAX), SMax(INT_MIN). Signedness
            // and runtime CBUF contents cannot change those identities.
            const u32 neutral = source->GetOpcode() == IR::Opcode::UMin32 ? ~u32{0} :
                                source->GetOpcode() == IR::Opcode::UMax32 ? 0U :
                                source->GetOpcode() == IR::Opcode::SMin32 ? 0x7FFFFFFFU :
                                                                           0x80000000U;
            const auto is_phi = [&](IR::Value operand) {
                return SkipMaskedPhiIdentityAlias(operand) == phi;
            };
            const auto is_neutral = [&](IR::Value operand) {
                return operand.IsImmediate() && operand.Type() == IR::Type::U32 &&
                       operand.U32() == neutral;
            };
            if (is_phi(source->Arg(0)) && is_neutral(source->Arg(1))) {
                incoming = source->Arg(0);
                break;
            }
            if (is_phi(source->Arg(1)) && is_neutral(source->Arg(0))) {
                incoming = source->Arg(1);
                break;
            }
            if (!is_phi(source->Arg(0)) || !is_phi(source->Arg(1))) return false;
            incoming = source->Arg(0);
            break;
        }
        case IR::Opcode::BitwiseXor32:
        case IR::Opcode::IAdd32:
            if (!follow_neutral_binary(0)) return false;
            break;
        case IR::Opcode::SelectU32: {
            // Both branches must preserve the identical loop value.
            // Two SSA aliases (Identity/ConditionRef) of Phi are just as
            // invariant as Select(cond, Phi, Phi). Do not choose an arm if
            // either has arithmetic, an independent seed or an alias cycle.
            const IR::Value lhs = source->Arg(1).Resolve();
            const IR::Value rhs = source->Arg(2).Resolve();
            if (lhs != rhs &&
                (SkipMaskedPhiIdentityAlias(lhs) != phi ||
                 SkipMaskedPhiIdentityAlias(rhs) != phi)) return false;
            incoming = lhs;
            break;
        }
        case IR::Opcode::IMul32:
            if (!follow_neutral_binary(1)) return false;
            break;
        case IR::Opcode::BitFieldInsert: {
            // The IR's bitfield insertion has no effect when the inserted
            // field is empty or begins after the 32-bit destination, and it
            // yields the inserted word when the whole 32-bit word is written
            // at offset zero. Prove those immediate bounds first; a partial
            // field may alter the handle on each loop.
            const IR::Value offset = source->Arg(2).Resolve();
            const IR::Value count = source->Arg(3).Resolve();
            if (!offset.IsImmediate() || !count.IsImmediate() ||
                offset.Type() != IR::Type::U32 || count.Type() != IR::Type::U32) return false;
            if (count.U32() == 0 || offset.U32() >= 32) {
                incoming = source->Arg(0);
                break;
            }
            if (offset.U32() == 0 && count.U32() >= 32) {
                incoming = source->Arg(1);
                break;
            }
            return false;
        }
        case IR::Opcode::BitFieldUExtract:
        case IR::Opcode::BitFieldSExtract: {
            // Extracting all 32 bits at offset zero is an identity for both
            // signed and unsigned reads. Partial/variable fields are not.
            const IR::Value offset = source->Arg(1).Resolve();
            const IR::Value count = source->Arg(2).Resolve();
            if (!offset.IsImmediate() || !count.IsImmediate() ||
                offset.Type() != IR::Type::U32 || count.Type() != IR::Type::U32 ||
                offset.U32() != 0 || count.U32() < 32) return false;
            incoming = source->Arg(0);
            break;
        }
        case IR::Opcode::ISub32: {
            // x - 0 == x; 0 - x is NOT an identity.
            const IR::Value rhs = source->Arg(1).Resolve();
            if (!rhs.IsImmediate() || rhs.Type() != IR::Type::U32 ||
                rhs.U32() != 0) return false;
            incoming = source->Arg(0);
            break;
        }
        case IR::Opcode::ShiftLeftLogical32:
        case IR::Opcode::ShiftRightLogical32:
        case IR::Opcode::ShiftRightArithmetic32: {
            // All 32-bit shifts preserve their input only at shift zero.
            // Any non-zero shift may alter a texture's descriptor index.
            const IR::Value rhs = source->Arg(1).Resolve();
            if (!rhs.IsImmediate() || rhs.Type() != IR::Type::U32 ||
                rhs.U32() != 0) return false;
            incoming = source->Arg(0);
            break;
        }
        default:
            return false;
        }
    }
    return false;
}

// Identity and ConditionRef carry exactly the same SSA word. An alias
// between a masked loop backedge and its Phi must not turn a proved
// fixed-point into a false cycle. Never cross an arithmetic operation or
// a cyclic alias graph while finding the original operation.
const IR::Inst* SkipMaskedPhiIdentityAlias(IR::Value value) {
    boost::container::small_vector<const IR::Inst*, 16> visited;
    for (u32 depth = 0; depth < 16; ++depth) {
        const auto* const source = value.TryInstRecursive();
        if (!source || std::ranges::find(visited, source) != visited.end())
            return nullptr;
        switch (source->GetOpcode()) {
        case IR::Opcode::Identity:
        case IR::Opcode::ConditionRef:
            visited.push_back(source);
            value = source->Arg(0).Resolve();
            break;
        default:
            return source;
        }
    }
    return nullptr;
}

// A loop applying an AND/OR mask does not change the descriptor if EVERY
// initial value already satisfies that mask. This is a fixed-point proof,
// not a fallback to the first reachable CBUF. Only a two-arm Phi with one
// masked backedge (possibly behind neutral SSA aliases) and an explicitly
// constrained seed is supported.
bool IsIdempotentMaskedPhiBackedge(IR::Value incoming, const IR::Inst* phi) {
    if (phi->NumArgs() != 2) return false;
    const auto* operation = SkipMaskedPhiIdentityAlias(incoming);
    if (!operation) return false;
    const auto opcode = operation->GetOpcode();
    if (opcode != IR::Opcode::BitwiseAnd32 &&
        opcode != IR::Opcode::BitwiseOr32) return false;
    const auto lhs = operation->Arg(0).Resolve();
    const auto rhs = operation->Arg(1).Resolve();
    const IR::Value constant = lhs.IsImmediate() ? lhs : rhs;
    const IR::Value value = lhs.IsImmediate() ? rhs : lhs;
    if (!constant.IsImmediate() || constant.Type() != IR::Type::U32 ||
        !IsUnchangedPhiBackedge(value, phi)) return false;
    const u32 fixed_bits = constant.U32();
    const auto seed_satisfies = [&](IR::Value seed) {
        seed = seed.Resolve();
        if (seed.IsImmediate()) {
            if (seed.Type() != IR::Type::U32) return false;
            const u32 raw = seed.U32();
            return opcode == IR::Opcode::BitwiseAnd32
                ? (raw & ~fixed_bits) == 0
                : (raw & fixed_bits) == fixed_bits;
        }
        const auto* source = SkipMaskedPhiIdentityAlias(seed);
        if (!source || source->GetOpcode() != opcode) return false;
        const auto a = source->Arg(0).Resolve();
        const auto b = source->Arg(1).Resolve();
        const IR::Value seed_constant = a.IsImmediate() ? a : b;
        const IR::Value seed_value = a.IsImmediate() ? b : a;
        if (!seed_constant.IsImmediate() ||
            seed_constant.Type() != IR::Type::U32 ||
            seed_value.IsImmediate()) return false;
        const u32 seed_bits = seed_constant.U32();
        return opcode == IR::Opcode::BitwiseAnd32
            ? (seed_bits & ~fixed_bits) == 0
            : (seed_bits & fixed_bits) == fixed_bits;
    };
    u32 backedges{};
    for (size_t arg = 0; arg < phi->NumArgs(); ++arg) {
        const auto candidate = phi->Arg(arg).Resolve();
        if (SkipMaskedPhiIdentityAlias(candidate) == operation) {
            ++backedges;
        } else if (!seed_satisfies(candidate)) {
            return false;
        }
    }
    return backedges == 1;
}

// A two-input loop Phi seeded by S and updated with Select(c, Phi, S)
// remains S on every iteration, regardless of the runtime condition. This
// is an exact SSA fixed point, not permission to choose either CBUF of a
// genuinely dynamic Select. Require an independent seed: otherwise a
// cyclic seed could manufacture a false constant texture provenance.
bool IsSeedPreservingSelectPhiBackedge(IR::Value incoming, const IR::Inst* phi) {
    if (phi->NumArgs() != 2) return false;
    const auto* select = SkipMaskedPhiIdentityAlias(incoming);
    if (!select || select->GetOpcode() != IR::Opcode::SelectU32) return false;
    const auto left = select->Arg(1).Resolve();
    const auto right = select->Arg(2).Resolve();
    for (size_t arg = 0; arg < 2; ++arg) {
        if (SkipMaskedPhiIdentityAlias(phi->Arg(arg)) != select) continue;
        const auto seed = phi->Arg(1 - arg).Resolve();
        if (!seed.IsImmediate()) {
            const auto* source = seed.TryInstRecursive();
            if (!source) return false;
            boost::container::small_vector<const IR::Inst*, 16> pending{source};
            boost::container::small_vector<const IR::Inst*, 16> seen;
            while (!pending.empty()) {
                const auto* node = pending.back();
                pending.pop_back();
                if (node->GetOpcode() == IR::Opcode::Phi ||
                    node->GetOpcode() == IR::Opcode::UndefU32)
                    return false;
                if (std::ranges::find(seen, node) != seen.end()) continue;
                if (seen.size() >= 128) return false;
                seen.push_back(node);
                for (size_t i = 0; i < node->NumArgs(); ++i) {
                    const auto value = node->Arg(i).Resolve();
                    if (value.IsImmediate()) continue;
                    const auto* dependency = value.TryInstRecursive();
                    if (!dependency || pending.size() >= 128) return false;
                    pending.push_back(dependency);
                }
            }
        }
        const auto same_seed = [&](IR::Value arm) {
            arm = arm.Resolve();
            if (arm == seed) return true;
            if (seed.IsImmediate()) return false;
            // A depth-exhausted or cyclic alias walk returns nullptr.
            // Two such failures are NOT a proof of equivalent handles.
            const IR::Inst* const root = SkipMaskedPhiIdentityAlias(seed);
            return root && SkipMaskedPhiIdentityAlias(arm) == root;
        };
        const bool self_left = SkipMaskedPhiIdentityAlias(left) == phi;
        const bool self_right = SkipMaskedPhiIdentityAlias(right) == phi;
        if ((self_left && same_seed(right)) ||
            (self_right && same_seed(left)) ||
            (same_seed(left) && same_seed(right)))
            return true;
    }
    return false;
}

std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {
    // As in the upstream handle tracker, a memory load's operands describe
    // its address, not the value it returned. Encore has no general memory
    // handle program yet: stop rather than let BFS publish an address word.
    if (IsTextureInstruction(*inst))
        throw NotImplementedException("Bindless handle from texture result");
    switch (inst->GetOpcode()) {
    case IR::Opcode::GetCbufU8: case IR::Opcode::GetCbufS8:
    case IR::Opcode::GetCbufU16: case IR::Opcode::GetCbufS16:
    case IR::Opcode::GetCbufF32:
    case IR::Opcode::LoadGlobalU8: case IR::Opcode::LoadGlobalS8:
    case IR::Opcode::LoadGlobalU16: case IR::Opcode::LoadGlobalS16:
    case IR::Opcode::LoadGlobal32: case IR::Opcode::LoadGlobal64:
    case IR::Opcode::LoadGlobal128:
    case IR::Opcode::LoadStorageU8: case IR::Opcode::LoadStorageS8:
    case IR::Opcode::LoadStorageU16: case IR::Opcode::LoadStorageS16:
    case IR::Opcode::LoadStorage32: case IR::Opcode::LoadStorage64:
    case IR::Opcode::LoadStorage128: case IR::Opcode::LoadLocal:
    case IR::Opcode::LoadSharedU8: case IR::Opcode::LoadSharedS8:
    case IR::Opcode::LoadSharedU16: case IR::Opcode::LoadSharedS16:
    case IR::Opcode::LoadSharedU32: case IR::Opcode::LoadSharedU64:
    case IR::Opcode::LoadSharedU128:
        throw NotImplementedException("Bindless handle from unsupported memory load");
    default:
        throw NotImplementedException("Unsupported bindless handle operation {}",
                                      inst->GetOpcode());
    case IR::Opcode::Phi: {
        // ResolveConditionalPhi already handles a proved control-flow arm.
        // For an unresolved join, undefined incoming values impose no
        // constraint; every defined arm must reflect the same expression.
        std::optional<ConstBufferAddr> chosen;
        for (size_t arg = 0; arg < inst->NumArgs(); ++arg) {
            // A direct/identity loop backedge cannot change the SSA value.
            // Skip only that proven invariant; every other incoming arm is
            // tracked and compared before publishing a descriptor.
            if (IsUnchangedPhiBackedge(inst->Arg(arg), inst) ||
                IsIdempotentMaskedPhiBackedge(inst->Arg(arg), inst) ||
                IsSeedPreservingSelectPhiBackedge(inst->Arg(arg), inst)) continue;
            const auto incoming = ResolveTextureHandleValue(inst->Arg(arg), block);
            const auto* source = incoming.TryInstRecursive();
            if (source && source->GetOpcode() == IR::Opcode::UndefU32) continue;
            const auto value = TrackCached(incoming, env, host_info, block);
            if (!value || (chosen && !SameHandleExpression(*chosen, *value)))
                throw NotImplementedException("Distinct bindless handle phi arms");
            chosen = value;
        }
        if (!chosen) throw NotImplementedException("Undefined bindless handle phi");
        // A dead-source CBUF is a literal handle, not a memory dependency.
        // Lower it as such so Vulkan need not bind/read a discarded bank.
        if (const auto constant = ConstantTextureHandleValue(*chosen))
            return LiteralHandle(*constant);
        return chosen;
    }
    case IR::Opcode::SelectU32: {
        // The resolver already folds literal conditions and identical SSA
        // arms. A different SSA read can still describe the exact same
        // handle. Otherwise a generic BFS must not pick just one arm.
        auto lhs = TrackCached(inst->Arg(1), env, host_info, block);
        auto rhs = TrackCached(inst->Arg(2), env, host_info, block);
        if (!lhs || !rhs || !SameHandleExpression(*lhs, *rhs))
            throw NotImplementedException("Distinct bindless handle select arms");
        if (const auto constant = ConstantTextureHandleValue(*lhs))
            return LiteralHandle(*constant);
        return lhs;
    }
    case IR::Opcode::BitwiseXor32:
    case IR::Opcode::BitwiseOr32: {
        std::optional lhs{TrackCached(inst->Arg(0), env, host_info, block)};
        std::optional rhs{TrackCached(inst->Arg(1), env, host_info, block)};
        if (!lhs || !rhs) {
            throw NotImplementedException("Unresolved bindless handle binary operand");
        }
        if (inst->GetOpcode() == IR::Opcode::BitwiseXor32) {
            if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) std::swap(lhs, rhs);
            if (rhs->index == IMMEDIATE_HANDLE_CBUF_INDEX) {
                if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)
                    return LiteralHandle(lhs->offset ^ rhs->offset);
                RemoveForcedHandleBits(*lhs);
                if (VariableHandleBits(*lhs) & rhs->offset)
                    throw NotImplementedException("Bindless handle XOR inverts variable bits");
                lhs->literal_bits ^= rhs->offset;
                return lhs;
            }
            RemoveForcedHandleBits(*lhs);
            RemoveForcedHandleBits(*rhs);
            const u32 lhs_bits = VariableHandleBits(*lhs);
            const u32 rhs_bits = VariableHandleBits(*rhs);
            if ((lhs_bits & rhs->literal_bits) || (rhs_bits & lhs->literal_bits))
                throw NotImplementedException("Bindless handle XOR inverts variable bits");
            const u32 literal = lhs->literal_bits ^ rhs->literal_bits;
            if (!lhs->has_secondary && !rhs->has_secondary &&
                SameHandlePrimarySource(*lhs, *rhs) && lhs->count == rhs->count) {
                lhs->primary_mask ^= rhs->primary_mask;
                lhs->literal_bits = literal;
                return lhs;
            }
            if (lhs_bits & rhs_bits)
                throw NotImplementedException("Overlapping variable bindless handle XOR terms");
            // Disjoint variable bits can be combined by OR; constants
            // still need XOR, not OR, including equal forced-one bits.
            lhs->literal_bits = literal;
            rhs->literal_bits = 0;
        }
        return CombineHandleOr(lhs, rhs);
    }
    case IR::Opcode::UMin32:
    case IR::Opcode::UMax32:
    case IR::Opcode::SMin32:
    case IR::Opcode::SMax32: {
        const auto lhs = TrackCached(inst->Arg(0), env, host_info, block);
        const auto rhs = TrackCached(inst->Arg(1), env, host_info, block);
        if (!lhs || !rhs)
            throw NotImplementedException("Unresolved bindless handle min/max operand");
        if (SameHandleExpression(*lhs, *rhs)) return CanonicalizeConstantHandle(*lhs);
        const auto parts = [](const ConstBufferAddr& addr) {
            if (addr.index == IMMEDIATE_HANDLE_CBUF_INDEX)
                return std::pair{addr.offset, 0U};
            return std::pair{addr.literal_bits, VariableHandleBits(addr)};
        };
        const auto [lhs_fixed, lhs_variable] = parts(*lhs);
        const auto [rhs_fixed, rhs_variable] = parts(*rhs);
        const auto opcode = inst->GetOpcode();
        const auto choose = ChooseOrderedHandle(
            lhs_fixed, lhs_variable, rhs_fixed, rhs_variable,
            opcode == IR::Opcode::UMin32 || opcode == IR::Opcode::SMin32,
            opcode == IR::Opcode::SMin32 || opcode == IR::Opcode::SMax32);
        if (choose) return CanonicalizeConstantHandle(*choose ? *lhs : *rhs);
        // An overlapping range may choose a different operand at draw time.
        // Never let generic provenance search publish just the first word.
        throw NotImplementedException("Bindless handle min/max needs a general program");
    }
    case IR::Opcode::BitwiseNot32:
    case IR::Opcode::INeg32: {
        const auto operand = TrackCached(inst->Arg(0), env, host_info, block);
        if (!operand || operand->index != IMMEDIATE_HANDLE_CBUF_INDEX)
            throw NotImplementedException("Variable bindless handle unary arithmetic");
        return LiteralHandle(inst->GetOpcode() == IR::Opcode::BitwiseNot32
                                 ? ~operand->offset : 0U - operand->offset);
    }
    case IR::Opcode::IAdd32:
    case IR::Opcode::ISub32:
    case IR::Opcode::IMul32: {
        auto lhs = TrackCached(inst->Arg(0), env, host_info, block);
        auto rhs = TrackCached(inst->Arg(1), env, host_info, block);
        if (!lhs || !rhs)
            throw NotImplementedException("Unresolved bindless handle arithmetic operand");
        const auto opcode = inst->GetOpcode();
        const auto literal = [](const ConstBufferAddr& addr) {
            return addr.index == IMMEDIATE_HANDLE_CBUF_INDEX;
        };
        if (literal(*lhs) && literal(*rhs)) {
            const u32 a = lhs->offset, b = rhs->offset;
            return LiteralHandle(opcode == IR::Opcode::IAdd32 ? a + b :
                                 opcode == IR::Opcode::ISub32 ? a - b : a * b);
        }
        if (opcode == IR::Opcode::ISub32) {
            if (literal(*rhs) && rhs->offset == 0) return lhs;
            if (SameHandleExpression(*lhs, *rhs)) return LiteralHandle(0);
            throw NotImplementedException("Bindless handle subtraction needs a general program");
        }
        if (opcode == IR::Opcode::IMul32) {
            if (literal(*lhs)) std::swap(lhs, rhs);
            if (literal(*rhs)) {
                if (rhs->offset == 0) return LiteralHandle(0);
                if (std::has_single_bit(rhs->offset))
                    return ShiftExactHandle(*lhs, static_cast<u32>(std::countr_zero(rhs->offset)),
                                            false);
            }
            throw NotImplementedException("Bindless handle multiplication needs a general program");
        }
        // Doubling an identical reflected word is exactly a logical shift
        // in modulo-32-bit arithmetic, even when addition would carry.
        if (SameHandleExpression(*lhs, *rhs)) return ShiftExactHandle(*lhs, 1, false);
        // Addition is exactly OR only if the possible one-bits cannot
        // overlap. This is a proof over all source words, not today's CBUF.
        const auto possible = [&](const ConstBufferAddr& addr) {
            return literal(addr) ? addr.offset : VariableHandleBits(addr) | addr.literal_bits;
        };
        if (possible(*lhs) & possible(*rhs))
            throw NotImplementedException("Bindless handle addition can carry");
        return CombineHandleOr(lhs, rhs);
    }
    case IR::Opcode::BitFieldUExtract:
    case IR::Opcode::BitFieldSExtract: {
        const auto offset = ResolveTextureHandleValue(inst->Arg(1), block);
        const auto count = ResolveTextureHandleValue(inst->Arg(2), block);
        if (!offset.IsImmediate() || !count.IsImmediate())
            throw NotImplementedException("Variable bindless handle extraction field");
        const bool sign = inst->GetOpcode() == IR::Opcode::BitFieldSExtract;
        if (count.U32() == 0 || (!sign && offset.U32() >= 32))
            return LiteralHandle(0);
        // Match constant propagation and the bounded guest BFE lowering.
        const u32 first = (std::min)(offset.U32(), 31U);
        const u32 width = (std::min)(count.U32(), 32U - first);
        auto base = TrackCached(inst->Arg(0), env, host_info, block);
        if (!base) throw NotImplementedException("Unresolved bindless handle extraction");
        auto field = MaskExactHandle(ShiftExactHandle(*base, first, true), HandleFieldMask(width));
        if (!sign || width == 32) return field;
        const u32 sign_bit = 1U << (width - 1);
        const u32 extension = ~HandleFieldMask(width);
        if (field.index == IMMEDIATE_HANDLE_CBUF_INDEX)
            return LiteralHandle(field.offset | ((field.offset & sign_bit) ? extension : 0U));
        // A replicated variable sign would need a more general descriptor
        // program. Constant signs can be represented exactly by this ABI.
        if (field.literal_bits & sign_bit) {
            field.literal_bits |= extension;
        } else if (VariableHandleBits(field) & sign_bit) {
            throw NotImplementedException("Variable bindless handle sign extension");
        }
        return field;
    }
    case IR::Opcode::BitFieldInsert: {
        const auto offset = ResolveTextureHandleValue(inst->Arg(2), block);
        const auto count = ResolveTextureHandleValue(inst->Arg(3), block);
        if (!offset.IsImmediate() || !count.IsImmediate())
            throw NotImplementedException("Variable bindless handle insertion field");
        const u32 first = offset.U32();
        const u32 bits = count.U32();
        const auto track_operand = [&](size_t arg) {
            auto result = TrackCached(inst->Arg(arg), env, host_info, block);
            if (!result) throw NotImplementedException("Unresolved bindless handle insertion");
            return *result;
        };
        if (bits == 0 || first >= 32) return track_operand(0);
        const u32 width = (std::min)(bits, 32U - first);
        if (width == 32) return track_operand(1);
        const u32 mask = HandleFieldMask(width) << first;
        const auto base = MaskExactHandle(track_operand(0), ~mask);
        const auto insert = MaskExactHandle(ShiftExactHandle(track_operand(1), first, false), mask);
        return CombineHandleOr(base, insert);
    }
    case IR::Opcode::ShiftRightArithmetic32: {
        const auto shift = ResolveTextureHandleValue(inst->Arg(1), block);
        if (!shift.IsImmediate())
            throw NotImplementedException("Variable bindless handle arithmetic shift");
        const auto operand = TrackCached(inst->Arg(0), env, host_info, block);
        if (!operand) throw NotImplementedException("Unresolved bindless handle arithmetic shift");
        // Match constant propagation: counts >= 31 fill with the sign bit.
        const u32 amount = (std::min)(shift.U32(), 31U);
        if (amount == 0) return operand;
        constexpr u32 sign_bit = 0x80000000U;
        const u32 extension = ~0U << (32U - amount);
        if (operand->index == IMMEDIATE_HANDLE_CBUF_INDEX) {
            const u32 word = operand->offset;
            return LiteralHandle((word >> amount) | ((word & sign_bit) ? extension : 0U));
        }
        // Replicating an unknown sign needs a general handle program.
        // A forced-one or provably zero sign is representable as-is.
        const bool negative = (operand->literal_bits & sign_bit) != 0;
        if (!negative && (VariableHandleBits(*operand) & sign_bit))
            throw NotImplementedException("Variable bindless handle arithmetic shift sign");
        auto result = ShiftExactHandle(*operand, amount, true);
        if (!negative) return result;
        if (result.index == IMMEDIATE_HANDLE_CBUF_INDEX)
            return LiteralHandle(result.offset | extension);
        result.literal_bits |= extension;
        return result;
    }
    case IR::Opcode::ShiftLeftLogical32:
    case IR::Opcode::ShiftRightLogical32: {
        const bool right = inst->GetOpcode() == IR::Opcode::ShiftRightLogical32;
        const IR::Value shift{ResolveTextureHandleValue(inst->Arg(1), block)};
        if (!shift.IsImmediate()) {
            throw NotImplementedException("Variable bindless handle shift");
        }
        std::optional lhs{TrackCached(inst->Arg(0), env, host_info, block)};
        if (!lhs) throw NotImplementedException("Unresolved bindless handle shift operand");
        // Shifting a handle can discard every bit from one CBUF of a
        // reflected pair. Prune that dead source before Phi/Select compares
        // identities; retain the exact live word and guest bit positions.
        return ShiftExactHandle(*lhs, shift.U32(), right);
    }
    case IR::Opcode::BitwiseAnd32: {
        IR::Value op1{ResolveTextureHandleValue(inst->Arg(0), block)};
        IR::Value op2{ResolveTextureHandleValue(inst->Arg(1), block)};
        if (op1.IsImmediate()) {
            std::swap(op1, op2);
        }
        if (!op2.IsImmediate() && !op1.IsImmediate()) {
            // Prefer a descriptor expression valid for every CBUF value.
            // If that is not representable, retain the established
            // bank-1 specialized mask path and its environment read.
            const auto lhs = TrackCached(op1, env, host_info, block);
            const auto rhs = TrackCached(op2, env, host_info, block);
            if (lhs && rhs) {
                if (auto exact = IntersectHandleExpressions(*lhs, *rhs)) return exact;
            }
            if (const auto mask = TryGetConstant(op1, env)) {
                op1 = op2;
                op2 = IR::Value{*mask};
            } else if (const auto mask = TryGetConstant(op2, env)) {
                op2 = IR::Value{*mask};
            } else {
                throw NotImplementedException("Distinct variable bindless handle AND terms");
            }
        }
        // Even a zero-masked handle must retain its CBUF source for
        // descriptor reflection and TIC identity. Track valid descriptors
        // normally, and short-circuit ONLY an exact proven zero mask when
        // the irrelevant SSA dependency is a known deterministic cycle.
        std::optional<ConstBufferAddr> lhs;
        try {
            lhs = TrackCached(op1, env, host_info, block);
        } catch (const NotImplementedException& exception) {
            if (op2.IsImmediate() && op2.U32() == 0 &&
                std::string_view{exception.what()} ==
                    "Cyclic bindless handle expression is not implemented") {
                return LiteralHandle(0);
            }
            throw;
        }
        if (!lhs) throw NotImplementedException("Unresolved bindless handle mask operand");
        if (lhs) {
            if (lhs->index == IMMEDIATE_HANDLE_CBUF_INDEX)
                return LiteralHandle(lhs->offset & op2.U32());
            lhs->literal_bits &= op2.U32();
            // A mask is not a shift: preserve every bit of the actual AND.
            AppendTextureHandleMask(lhs->primary_mask, lhs->shift_left, op2.U32());
            if (lhs->has_secondary) {
                AppendTextureHandleMask(lhs->secondary_mask, lhs->secondary_shift_left, op2.U32());
            }
        }
        // AND may eliminate exactly one side of a reflected CBUF pair.
        // Canonicalize it before Phi/Select compares descriptor identities.
        // An entirely constant/masked pair keeps its original CBUF owner:
        // reducing that case to an immediate loses TIC reflection provenance.
        if (lhs->has_secondary && (VariableHandleBits(*lhs) & ~lhs->literal_bits) != 0) {
            return PruneDeadHandlePair(*lhs);
        }
        return lhs;
        break;
    }
    case IR::Opcode::CompositeExtractU32x2: {
        // The two words of GetCbufU32x2 come from the original guest byte
        // offset and that offset + 4. Reflect exactly the selected word;
        // never use the other lane's TIC identity. Refuse indirect vectors.
        const auto element = inst->Arg(1).Resolve();
        const auto* source = inst->Arg(0).TryInstRecursive();
        if (element.IsImmediate() && element.U32() < 2 && source &&
            source->GetOpcode() == IR::Opcode::GetCbufU32x2) {
            auto word = TryGetConstBuffer(source, env, host_info, block);
            if (!word) return std::nullopt;
            if (element.U32() == 1) {
                // Both lanes share the original eight-byte CBUF read and
                // its array extent. Each upper word occupies bytes [4,8)
                // within the very same entry; applying an extra eight-byte
                // bound after +4 would falsely discard the final valid entry.
                word->offset += 4U;
            }
            return word;
        }
        throw NotImplementedException("Bindless handle from unresolved wide load");
    }
    case IR::Opcode::CompositeExtractU32x3:
    case IR::Opcode::CompositeExtractU32x4:
        throw NotImplementedException("Bindless handle from unresolved wide load");
    case IR::Opcode::GetCbufU32x2:
    case IR::Opcode::GetCbufU32:
        break;
    }
    const IR::Value index{inst->Arg(0).Resolve()};
    const IR::Value offset{inst->Arg(1).Resolve()};
    if (!index.IsImmediate()) {
        // The bank selector may itself be a CBUF word; it is not the handle.
        throw NotImplementedException("Variable bindless handle CBUF bank");
    }
    // A guest CBUF number can never name an internal handle sentinel.
    if (index.U32() >= Info::MAX_CBUFS)
        throw NotImplementedException("Invalid bindless handle CBUF bank");
    if (offset.IsImmediate()) {
        return ConstBufferAddr{
            .index = index.U32(),
            .offset = offset.U32(),
            .shift_left = 0,
            .secondary_index = 0,
            .secondary_offset = 0,
            .secondary_shift_left = 0,
            .dynamic_offset = {},
            .count = 1,
            .has_secondary = false,
        };
    }
    const IR::Inst* const offset_inst{offset.TryInstRecursive()};
    if (!offset_inst) throw NotImplementedException("Invalid bindless handle CBUF offset");
    u32 base_offset{};
    IR::U32 dynamic_offset{offset};
    if (offset_inst->GetOpcode() == IR::Opcode::IAdd32) {
        const auto lhs = offset_inst->Arg(0).Resolve();
        const auto rhs = offset_inst->Arg(1).Resolve();
        if (lhs.IsImmediate()) {
            base_offset = lhs.U32();
            dynamic_offset = IR::U32{rhs};
        } else if (rhs.IsImmediate()) {
            base_offset = rhs.U32();
            dynamic_offset = IR::U32{lhs};
        } else {
            throw NotImplementedException("Bindless handle CBUF offset has no fixed base");
        }
    } else if (offset_inst->GetOpcode() != IR::Opcode::ShiftLeftLogical32 &&
               !DecodeScaledTextureIndex(dynamic_offset)) {
        throw NotImplementedException("Unsupported bindless handle CBUF offset");
    }
    // Do not reinterpret a known non-representable multiplier as the
    // legacy eight-byte stride merely because it sits under a fixed base.
    const auto* dynamic = dynamic_offset.TryInstRecursive();
    if (dynamic && dynamic->GetOpcode() == IR::Opcode::IMul32 &&
        !DecodeScaledTextureIndex(dynamic_offset))
        throw NotImplementedException("Unsupported bindless handle CBUF multiplier");
    // A dynamic offset that is not a proved scaled descriptor index has no
    // descriptor stride. Refuse it instead of defaulting to eight-byte
    // elements and truncating the live byte offset in the clamp.
    if (!DecodeScaledTextureIndex(dynamic_offset)) {
        throw NotImplementedException("Unsupported bindless handle CBUF offset");
    }
    auto const size_shift = DynamicDescriptorSizeShift(dynamic_offset);
    auto const sampled_limit = (std::max)(1U, (std::min)(host_info.max_per_stage_descriptor_sampled_images,
                                                         host_info.max_descriptor_set_sampled_images));
    auto const resource_limit = (std::max)(1U, host_info.max_per_stage_resources);
    return ConstBufferAddr{
        .index = index.U32(),
        .offset = base_offset,
        .shift_left = 0,
        .secondary_index = 0,
        .secondary_offset = 0,
        .secondary_shift_left = 0,
        .dynamic_offset = dynamic_offset,
        .count = (std::min)(DynamicDescriptorCount(base_offset, size_shift,
                                                   (std::min)({DESCRIPTOR_MAX_COUNT, sampled_limit,
                                                               resource_limit})),
                            DynamicDescriptorIndexLimit(dynamic_offset, size_shift)),
        .has_secondary = false,
    };
}

// Preserve the exact guest varying component supplying a bindless handle.
// The old bool discarded this identity and the rasterizer guessed the first
// integer input, which may be an unrelated vertex attribute.
std::optional<u32> IsAttributeSourcedHandle(const IR::Value& handle) {
    if (handle.IsImmediate()) return std::nullopt;
    const IR::Inst* inst{handle.InstRecursive()};
    if (!inst) return std::nullopt;
    if (inst->GetOpcode() == IR::Opcode::BitCastU32F32 && !inst->Arg(0).IsImmediate()) {
        inst = inst->Arg(0).InstRecursive();
    }
    if (!inst || (inst->GetOpcode() != IR::Opcode::GetAttribute &&
                  inst->GetOpcode() != IR::Opcode::GetAttributeU32))
        return std::nullopt;
    // Only generic varyings map to vertex attribute slots. System values
    // (PrimitiveId, VertexId, etc.) are not valid texture-handle sources.
    constexpr u32 first = static_cast<u32>(IR::Attribute::Generic0X);
    constexpr u32 last = static_cast<u32>(IR::Attribute::Generic31W);
    const u32 attribute = static_cast<u32>(inst->Arg(0).Attribute());
    if (attribute < first || attribute > last) return std::nullopt;
    if (!inst->Arg(1).IsEmpty() &&
        (!inst->Arg(1).IsImmediate() || inst->Arg(1).U32() != 0))
        return std::nullopt;
    return attribute;
}


// Builds a handle program (shader_info.h) for a value computed from constant buffer and storage
// buffer words; false when the value depends on anything else. Mirrors the Lichii/EglantinePS5
// draw-time handle programs: a handle the static tracker cannot prove invariant is evaluated from
// the live constant and storage buffer words when the pipeline binds the texture.
thread_local IR::Opcode g_handle_failure{IR::Opcode::Void}; // the first operation not supported

bool IsUndefined(IR::Opcode opcode) {
    return opcode == IR::Opcode::UndefU1 || opcode == IR::Opcode::UndefU8 ||
           opcode == IR::Opcode::UndefU16 || opcode == IR::Opcode::UndefU32 ||
           opcode == IR::Opcode::UndefU64;
}

thread_local std::unordered_map<const IR::Inst*, u32> g_handle_slots;
thread_local u32 g_handle_slot_count{};
thread_local int g_handle_depth{};
thread_local bool g_handle_too_deep{};
constexpr int MaxHandleDepth = 256;
// Each level leaves at most three values on the evaluator's stack while it builds an operand (the
// second mask of a BitFieldInsert), and the deepest one keeps at most four itself, so every
// program a build within the bound gives can be evaluated.
constexpr size_t MaxHandlePending = 3;
static_assert(MaxHandleDepth * MaxHandlePending + 1 <= MAX_HANDLE_PROGRAM_STACK);

bool BuildHandleNode(const IR::Value& value, std::vector<u32>& code, int& budget,
                     const IR::Block* block);

bool BuildHandleProgram(const IR::Value& value, std::vector<u32>& code, int& budget,
                        const IR::Block* block) {
    using Op = HandleOp;
    if (value.IsImmediate()) {
        return BuildHandleNode(value, code, budget, block);
    }
    if (g_handle_depth >= MaxHandleDepth) {
        g_handle_failure = value.InstRecursive()->GetOpcode();
        g_handle_too_deep = true;
        budget = -1;
        return false;
    }
    const bool outermost = g_handle_depth++ == 0;
    if (outermost) {
        g_handle_slots.clear();
        g_handle_slot_count = 0;
    }
    SCOPE_EXIT {
        --g_handle_depth;
        if (outermost) {
            g_handle_slots.clear();
            g_handle_slot_count = 0;
        }
    };
    const IR::Inst* const inst{value.InstRecursive()};
    bool result;
    if (const auto it = g_handle_slots.find(inst); it != g_handle_slots.end()) {
        if (it->second == ~0U) {
            // Reached again while building it: a loop carries the value, which no single
            // evaluation can give.
            g_handle_failure = IR::Opcode::Phi;
            result = false;
        } else {
            code.push_back(static_cast<u32>(Op::Load));
            code.push_back(it->second);
            result = true;
        }
    } else {
        g_handle_slots.emplace(inst, ~0U);
        const size_t start = code.size();
        const u32 first_slot = g_handle_slot_count;
        result = BuildHandleNode(value, code, budget, block);
        g_handle_slots.erase(inst);
        if (!result) {
            // The Tee of every value the dropped code kept goes with it: a later use of one of
            // them (another Phi input) must build it again, not load a slot nothing wrote.
            code.resize(start);
            std::erase_if(g_handle_slots, [first_slot](const auto& entry) {
                return entry.second != ~0U && entry.second >= first_slot;
            });
            g_handle_slot_count = first_slot;
        }
        if (result && inst->UseCount() > 1 && g_handle_slots.size() < 256) {
            const u32 slot = g_handle_slot_count++;
            g_handle_slots.emplace(inst, slot);
            code.push_back(static_cast<u32>(Op::Tee));
            code.push_back(slot);
        }
    }
    return result;
}

bool BuildHandleNode(const IR::Value& value, std::vector<u32>& code, int& budget,
                     const IR::Block* block) {
    if (--budget < 0) {
        return false;
    }
    using Op = HandleOp;
    const auto emit = [&](Op op) { code.push_back(static_cast<u32>(op)); };
    if (value.IsImmediate()) {
        emit(Op::Immediate);
        code.push_back(value.Type() == IR::Type::U1 ? (value.U1() ? 1U : 0U) : value.U32());
        return true;
    }
    const IR::Inst* const inst{value.InstRecursive()};
    const auto build = [&](size_t arg) { return BuildHandleProgram(inst->Arg(arg), code, budget, block); };
    const auto binary = [&](Op op) {
        if (!build(0) || !build(1)) return false;
        emit(op);
        return true;
    };
    const auto unary = [&](Op op) {
        if (!build(0)) return false;
        emit(op);
        return true;
    };
    // A word of a constant buffer read or of a storage buffer load, at byte offset +extra.
    const auto load_word = [&](const IR::Inst* source, u32 extra) {
        const auto add_extra = [&] {
            if (extra != 0) {
                emit(Op::Immediate);
                code.push_back(extra);
                emit(Op::Add);
            }
        };
        switch (source->GetOpcode()) {
        case IR::Opcode::GetCbufU32:
        case IR::Opcode::GetCbufU32x2: {
            const IR::Value index{source->Arg(0)};
            const IR::Value offset{source->Arg(1)};
            if (!index.IsImmediate() || index.U32() >= Info::MAX_CBUFS) return false;
            if (offset.IsImmediate()) {
                emit(Op::Cbuf);
                code.push_back(index.U32());
                code.push_back(offset.U32() + extra);
                return true;
            }
            if (!BuildHandleProgram(offset, code, budget, block)) return false;
            add_extra();
            emit(Op::CbufDynamic);
            code.push_back(index.U32());
            return true;
        }
        case IR::Opcode::LoadStorage32:
        case IR::Opcode::LoadStorage64:
        case IR::Opcode::LoadStorage128: {
            const IR::Value binding{source->Arg(0)};
            if (!binding.IsImmediate()) return false;
            if (!BuildHandleProgram(source->Arg(1), code, budget, block)) return false;
            add_extra();
            emit(Op::Storage);
            code.push_back(binding.U32());
            return true;
        }
        default:
            return false;
        }
    };
    switch (inst->GetOpcode()) {
    case IR::Opcode::Identity:
    case IR::Opcode::ConditionRef:
    case IR::Opcode::ShuffleIndex: // a value made uniform (R2UR): the same in every lane
    case IR::Opcode::VoteAny:      // of a condition on per-draw words only, the same in every lane
    case IR::Opcode::VoteAll:
        return build(0);
    case IR::Opcode::GetCbufU32:
    case IR::Opcode::LoadStorage32:
        return load_word(inst, 0);
    case IR::Opcode::CompositeExtractU32x2:
    case IR::Opcode::CompositeExtractU32x3:
    case IR::Opcode::CompositeExtractU32x4: {
        const IR::Value element{inst->Arg(1)};
        if (!element.IsImmediate() || inst->Arg(0).IsImmediate()) return false;
        return load_word(inst->Arg(0).InstRecursive(), element.U32() * 4);
    }
    case IR::Opcode::Phi: {
        // Keep the incoming value that is defined; of two, the one made uniform (the
        // register-to-uniform move a conditional block makes for the handle).
        const IR::Value resolved{ResolveConditionalPhi(value, block)};
        if (resolved.IsImmediate() || resolved.InstRecursive() != inst) {
            return BuildHandleProgram(resolved, code, budget, block);
        }
        // A draw-time program has no control-flow context: every defined incoming arm must
        // compute exactly the same handle code, otherwise the Phi depends on control flow the
        // program cannot evaluate and must be rejected by the static tracker.
        const size_t start = code.size();
        bool have_arm{};
        std::vector<u32> arm_code;
        for (size_t arg = 0; arg < inst->NumArgs(); ++arg) {
            const IR::Value incoming{inst->Arg(arg)};
            if (!incoming.IsImmediate() && IsUndefined(incoming.InstRecursive()->GetOpcode())) {
                continue;
            }
            const size_t arm_start = code.size();
            if (!BuildHandleProgram(incoming, code, budget, block)) {
                code.resize(start);
                return false;
            }
            if (!have_arm) {
                arm_code.assign(code.begin() + arm_start, code.end());
                have_arm = true;
            } else if (!std::equal(arm_code.begin(), arm_code.end(),
                                   code.begin() + arm_start, code.end())) {
                code.resize(start);
                return false;
            }
        }
        if (!have_arm) {
            code.resize(start);
            return false;
        }
        return true;
    }
    case IR::Opcode::IAdd32: return binary(Op::Add);
    case IR::Opcode::ISub32: return binary(Op::Sub);
    case IR::Opcode::IMul32: return binary(Op::Mul);
    case IR::Opcode::BitwiseAnd32: return binary(Op::And);
    case IR::Opcode::BitwiseOr32: return binary(Op::Or);
    case IR::Opcode::BitwiseXor32: return binary(Op::Xor);
    case IR::Opcode::ShiftLeftLogical32: return binary(Op::Shl);
    case IR::Opcode::ShiftRightLogical32: return binary(Op::Shr);
    case IR::Opcode::ShiftRightArithmetic32: return binary(Op::Sar);
    case IR::Opcode::INeg32: return unary(Op::Neg);
    case IR::Opcode::BitwiseNot32: return unary(Op::Not);
    case IR::Opcode::UMin32: return binary(Op::UMin);
    case IR::Opcode::UMax32: return binary(Op::UMax);
    case IR::Opcode::SMin32: return binary(Op::SMin);
    case IR::Opcode::SMax32: return binary(Op::SMax);
    case IR::Opcode::SLessThan: return binary(Op::SLt);
    case IR::Opcode::SLessThanEqual: return binary(Op::SLe);
    case IR::Opcode::SGreaterThan: return binary(Op::SGt);
    case IR::Opcode::SGreaterThanEqual: return binary(Op::SGe);
    case IR::Opcode::ULessThan: return binary(Op::ULt);
    case IR::Opcode::ULessThanEqual: return binary(Op::ULe);
    case IR::Opcode::UGreaterThan: return binary(Op::UGt);
    case IR::Opcode::UGreaterThanEqual: return binary(Op::UGe);
    case IR::Opcode::IEqual: return binary(Op::Eq);
    case IR::Opcode::INotEqual: return binary(Op::Ne);
    case IR::Opcode::LogicalAnd: return binary(Op::LAnd);
    case IR::Opcode::LogicalOr: return binary(Op::LOr);
    case IR::Opcode::LogicalXor: return binary(Op::LXor);
    case IR::Opcode::LogicalNot: return unary(Op::LNot);
    case IR::Opcode::GetZeroFromOp: // the flag a producing operation sets on its result
        if (!build(0)) return false;
        emit(Op::Immediate);
        code.push_back(0);
        emit(Op::Eq);
        return true;
    case IR::Opcode::GetSignFromOp:
        if (!build(0)) return false;
        emit(Op::Immediate);
        code.push_back(0);
        emit(Op::SLt);
        return true;
    case IR::Opcode::GetCarryFromOp: {
        // The carry of a 32-bit addition: the sum below an operand.
        const IR::Value op{inst->Arg(0)};
        if (op.IsImmediate() || op.InstRecursive()->GetOpcode() != IR::Opcode::IAdd32) {
            g_handle_failure = inst->GetOpcode();
            return false;
        }
        const IR::Inst* const add{op.InstRecursive()};
        if (!BuildHandleProgram(op, code, budget, block) ||
            !BuildHandleProgram(add->Arg(0), code, budget, block)) {
            return false;
        }
        emit(Op::ULt);
        return true;
    }
    case IR::Opcode::BitCastU32F32:
    case IR::Opcode::BitCastF32U32:
        return build(0);
    case IR::Opcode::UndefU1:
    case IR::Opcode::UndefU32:
        // Read before any write on some path: no value to compute, take zero.
        emit(Op::Immediate);
        code.push_back(0);
        return true;
    case IR::Opcode::BitFieldUExtract: {
        // (base >> offset) & ((1 << count) - 1), the shift by 32 giving the all-ones mask.
        const auto mask = [&] {
            emit(Op::Immediate);
            code.push_back(1);
            if (!build(2)) return false;
            emit(Op::Shl);
            emit(Op::Immediate);
            code.push_back(1);
            emit(Op::Sub);
            return true;
        };
        if (!build(0) || !build(1)) return false;
        emit(Op::Shr);
        if (!mask()) return false;
        emit(Op::And);
        return true;
    }
    case IR::Opcode::BitFieldSExtract: {
        // (base << (32 - offset - count)) >> (32 - count), arithmetic.
        if (!build(0)) return false;
        emit(Op::Immediate);
        code.push_back(32);
        if (!build(1)) return false;
        emit(Op::Sub);
        if (!build(2)) return false;
        emit(Op::Sub);
        emit(Op::Shl);
        emit(Op::Immediate);
        code.push_back(32);
        if (!build(2)) return false;
        emit(Op::Sub);
        emit(Op::Sar);
        return true;
    }
    case IR::Opcode::BitFieldInsert: {
        // (base & ~mask) | ((insert << offset) & mask), mask = ((1 << count) - 1) << offset.
        const auto mask = [&] {
            emit(Op::Immediate);
            code.push_back(1);
            if (!build(3)) return false;
            emit(Op::Shl);
            emit(Op::Immediate);
            code.push_back(1);
            emit(Op::Sub);
            if (!build(2)) return false;
            emit(Op::Shl);
            return true;
        };
        if (!build(0) || !mask()) return false;
        emit(Op::Not);
        emit(Op::And);
        if (!build(1) || !build(2)) return false;
        emit(Op::Shl);
        if (!mask()) return false;
        emit(Op::And);
        emit(Op::Or);
        return true;
    }
    case IR::Opcode::UClamp32:
    case IR::Opcode::SClamp32: {
        const bool is_signed = inst->GetOpcode() == IR::Opcode::SClamp32;
        if (!build(0) || !build(1)) return false;
        emit(is_signed ? Op::SMax : Op::UMax);
        if (!build(2)) return false;
        emit(is_signed ? Op::SMin : Op::UMin);
        return true;
    }
    case IR::Opcode::SelectU1:
    case IR::Opcode::SelectU32:
        if (!build(0) || !build(1) || !build(2)) return false;
        emit(Op::Select);
        return true;
    default:
        g_handle_failure = inst->GetOpcode();
        return false;
    }
}

// The place of each instruction of g_program in the order the backend emits them (program.blocks,
// which follows the syntax list), built when a texture index first needs it.
class EmissionOrder {
public:
    explicit EmissionOrder(const IR::Program& program) {
        size_t count{};
        for (const IR::Block* const block : program.blocks) {
            count += block->Instructions().size();
        }
        places.reserve(count);
        size_t place{};
        for (const IR::Block* const block : program.blocks) {
            for (const IR::Inst& inst : block->Instructions()) {
                places.emplace(&inst, place++);
            }
        }
    }

    /// Whether def is emitted before use.
    [[nodiscard]] bool Before(const IR::Inst* def, const IR::Inst* use) const {
        const auto def_place{places.find(def)};
        const auto use_place{places.find(use)};
        return def_place != places.end() && use_place != places.end() &&
               def_place->second < use_place->second;
    }

private:
    std::unordered_map<const IR::Inst*, size_t> places;
};

// Programs built while making the texture instructions of the pass running on this thread.
thread_local std::vector<std::vector<u32>>* g_handle_programs{};
thread_local const IR::Program* g_program{};
thread_local std::optional<EmissionOrder> g_emission_order;

// Whether the index word of a tracked address is emitted before the texture instruction. A search
// through a loop's Phi can reach a constant buffer read the loop makes after the instruction, and
// the backend has no value for that index where the instruction uses it. An index emitted earlier
// stays, also where it doesn't dominate the instruction (a read under the same condition as the
// texture, in an earlier block). An address of one element uses no index.
bool DynamicOffsetEmittedBefore(const ConstBufferAddr& addr, const IR::Inst& inst) {
    if (addr.count <= 1 || addr.dynamic_offset.IsEmpty() || addr.dynamic_offset.IsImmediate() ||
        g_program == nullptr) {
        return true;
    }
    if (!g_emission_order) {
        g_emission_order.emplace(*g_program);
    }
    return g_emission_order->Before(addr.dynamic_offset.InstRecursive(), &inst);
}

TextureInst MakeInst(Environment& env, IR::Block* block, IR::Inst& inst, const HostTranslateInfo& host_info) {
    ConstBufferAddr addr;
    if (IsBindless(inst)) {
        const IR::Value handle{ResolveTextureHandleValue(inst.Arg(0), block)};
        if (handle.IsImmediate() && handle.Type() == IR::Type::U32) {
            // Constant propagation (including a proved conditional Phi) can
            // produce the full raw handle. No CBUF read or address alignment
            // is required; zero is a valid raw handle too.
            return TextureInst{
                .cbuf = LiteralHandle(handle.U32()),
                .inst = &inst,
                .block = block,
            };
        }
        std::optional<ConstBufferAddr> track_addr;
        std::exception_ptr track_error;
        try {
            track_addr = TrackCached(handle, env, host_info, block);
        } catch (const NotImplementedException&) {
            // A handle the static tracker cannot prove identical on every path (distinct Phi or
            // Select arms, a cycle, an arithmetic expression) is tried as a draw-time program
            // below, like Lichii and EglantinePS5.
            track_error = std::current_exception();
        }

        const auto attribute_source = host_info.support_attribute_texture_handle
                                          ? IsAttributeSourcedHandle(handle)
                                          : std::nullopt;
        if (track_addr && DynamicOffsetEmittedBefore(*track_addr, inst)) {
            addr = PruneDeadHandlePair(*track_addr);
        } else if (attribute_source) {
            addr = ConstBufferAddr{
                .index = ATTRIBUTE_HANDLE_CBUF_INDEX,
                // No descriptor ABI change: this field is unused for the
                // sentinel and can carry the exact GenericN component.
                .offset = *attribute_source,
                .shift_left = 0,
                .secondary_index = 0,
                .secondary_offset = 0,
                .secondary_shift_left = 0,
                .dynamic_offset = {},
                .count = 1,
                .has_secondary = false,
            };
        } else {
            // Compute the handle from the live constant and storage buffer words when the
            // pipeline binds the texture.
            bool built{};
            if (g_handle_programs) {
                std::vector<u32> code;
                int budget = 4096;
                g_handle_failure = IR::Opcode::Void;
                g_handle_too_deep = false;
                built = BuildHandleProgram(inst.Arg(0), code, budget, block) && !g_handle_too_deep;
                if (const size_t need{built ? HandleProgramStackNeed(code) : 0};
                    need > MAX_HANDLE_PROGRAM_STACK) {
                    // Can't happen while MaxHandlePending holds
                    static std::atomic<int> refusals{};
                    if (refusals.fetch_add(1, std::memory_order_relaxed) < 32) {
                        LOG_WARNING(Shader,
                                    "Bindless {} handle program needs {} stack entries, over {}: "
                                    "not used",
                                    inst.GetOpcode(), need, MAX_HANDLE_PROGRAM_STACK);
                    }
                    g_handle_failure = IR::Opcode::Void; // No operation stopped the build
                    built = false;
                }
                if (built) {
                    auto& programs{*g_handle_programs};
                    auto it{std::ranges::find(programs, code)};
                    if (it == programs.end()) {
                        programs.push_back(std::move(code));
                        it = programs.end() - 1;
                    }
                    addr = ConstBufferAddr{
                        .index = 0,
                        .offset = 0,
                        .shift_left = 0,
                        .secondary_index = 0,
                        .secondary_offset = 0,
                        .secondary_shift_left = 0,
                        .dynamic_offset = {},
                        .count = 1,
                        .has_secondary = false,
                        .handle_program = static_cast<u32>(it - programs.begin()),
                    };
                }
            }
            if (!built) {
                // Fail closed: an unsupported or value-changing loop handle must not inherit
                // an unrelated CBUF word from its address computation or its initial arm.
                if (track_error) {
                    std::rethrow_exception(track_error);
                } else {
                    throw NotImplementedException("Failed to track bindless texture constant buffer (stopped at {})",
                                                  g_handle_failure);
                }
            }
        }
    } else {
        // Bound handles must not turn a guest bank into an internal sentinel.
        const u32 bank = env.TextureBoundBuffer();
        if (bank >= Info::MAX_CBUFS) {
            throw NotImplementedException("Invalid bound texture CBUF bank");
        }
        addr = ConstBufferAddr{
            .index = bank,
            .offset = inst.Arg(0).U32(),
            .shift_left = 0,
            .secondary_index = 0,
            .secondary_offset = 0,
            .secondary_shift_left = 0,
            .dynamic_offset = {},
            .count = 1,
            .has_secondary = false,
        };
    }
    return TextureInst{
        .cbuf = addr,
        .inst = &inst,
        .block = block,
    };
}

u32 GetTextureHandle(Environment& env, const ConstBufferAddr& cbuf) {
    if (cbuf.index == IMMEDIATE_HANDLE_CBUF_INDEX) return cbuf.offset;
    const u32 lhs_raw = TransformTextureHandleWord(env.ReadCbufValue(cbuf.index, cbuf.offset),
                                                   cbuf.primary_mask, cbuf.shift_left);
    const u32 rhs_raw = cbuf.has_secondary
        ? TransformTextureHandleWord(env.ReadCbufValue(cbuf.secondary_index, cbuf.secondary_offset),
                                     cbuf.secondary_mask, cbuf.secondary_shift_left)
        : 0U;
    return lhs_raw | rhs_raw | cbuf.literal_bits;
}

[[maybe_unused]] TextureType ReadTextureType(Environment& env, const ConstBufferAddr& cbuf) {
    return env.ReadTextureType(GetTextureHandle(env, cbuf));
}

[[maybe_unused]] TexturePixelFormat ReadTexturePixelFormat(Environment& env, const ConstBufferAddr& cbuf) {
    return env.ReadTexturePixelFormat(GetTextureHandle(env, cbuf));
}

[[maybe_unused]] bool IsTexturePixelFormatInteger(Environment& env, const ConstBufferAddr& cbuf) {
    return env.IsTexturePixelFormatInteger(GetTextureHandle(env, cbuf));
}

class Descriptors {
public:
    explicit Descriptors(TextureBufferDescriptors& texture_buffer_descriptors_,
                         ImageBufferDescriptors& image_buffer_descriptors_,
                         TextureDescriptors& texture_descriptors_,
                         ImageDescriptors& image_descriptors_)
        : texture_buffer_descriptors{texture_buffer_descriptors_},
          image_buffer_descriptors{image_buffer_descriptors_},
          texture_descriptors{texture_descriptors_}, image_descriptors{image_descriptors_} {}

    u32 Add(const TextureBufferDescriptor& desc) {
        return Add(texture_buffer_descriptors, desc, [&desc](const auto& existing) {
            return desc.cbuf_index == existing.cbuf_index &&
                   desc.cbuf_offset == existing.cbuf_offset &&
                   desc.shift_left == existing.shift_left &&
                   desc.primary_mask == existing.primary_mask &&
                   desc.literal_bits == existing.literal_bits &&
                   desc.secondary_mask == existing.secondary_mask &&
                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&
                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&
                   desc.secondary_shift_left == existing.secondary_shift_left &&
                   desc.secondary_is_dynamic == existing.secondary_is_dynamic &&
                   desc.count == existing.count && desc.size_shift == existing.size_shift &&
                   desc.has_secondary == existing.has_secondary &&
                   desc.handle_program == existing.handle_program;
        });
    }

    u32 Add(const ImageBufferDescriptor& desc) {
        const u32 index{Add(image_buffer_descriptors, desc, [&desc](const auto& existing) {
            return desc.format == existing.format && desc.cbuf_index == existing.cbuf_index &&
                   desc.cbuf_offset == existing.cbuf_offset && desc.count == existing.count &&
                   desc.shift_left == existing.shift_left &&
                   desc.primary_mask == existing.primary_mask &&
                   desc.literal_bits == existing.literal_bits &&
                   desc.has_secondary == existing.has_secondary &&
                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&
                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&
                   desc.secondary_shift_left == existing.secondary_shift_left &&
                   desc.secondary_is_dynamic == existing.secondary_is_dynamic &&
                   desc.secondary_mask == existing.secondary_mask &&
                   desc.size_shift == existing.size_shift &&
                   desc.handle_program == existing.handle_program;
        })};
        image_buffer_descriptors[index].is_written |= desc.is_written;
        image_buffer_descriptors[index].is_read |= desc.is_read;
        image_buffer_descriptors[index].is_integer |= desc.is_integer;
        return index;
    }

    u32 Add(const TextureDescriptor& desc) {
        const u32 index{Add(texture_descriptors, desc, [&desc](const auto& existing) {
            return desc.type == existing.type && desc.is_depth == existing.is_depth &&
                   desc.has_secondary == existing.has_secondary &&
                   desc.cbuf_index == existing.cbuf_index &&
                   desc.cbuf_offset == existing.cbuf_offset &&
                   desc.shift_left == existing.shift_left &&
                   desc.primary_mask == existing.primary_mask &&
                   desc.literal_bits == existing.literal_bits &&
                   desc.secondary_mask == existing.secondary_mask &&
                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&
                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&
                   desc.secondary_shift_left == existing.secondary_shift_left &&
                   desc.secondary_is_dynamic == existing.secondary_is_dynamic &&
                   desc.count == existing.count && desc.size_shift == existing.size_shift &&
                   desc.handle_program == existing.handle_program;
        })};
        // TODO: Read this from TIC
        texture_descriptors[index].is_multisample |= desc.is_multisample;
        texture_descriptors[index].is_integer |= desc.is_integer;
        return index;
    }

    u32 Add(const ImageDescriptor& desc) {
        const u32 index{Add(image_descriptors, desc, [&desc](const auto& existing) {
            return desc.type == existing.type && desc.format == existing.format &&
                   desc.cbuf_index == existing.cbuf_index &&
                   desc.cbuf_offset == existing.cbuf_offset && desc.count == existing.count &&
                   desc.shift_left == existing.shift_left &&
                   desc.primary_mask == existing.primary_mask &&
                   desc.literal_bits == existing.literal_bits &&
                   desc.has_secondary == existing.has_secondary &&
                   desc.secondary_cbuf_index == existing.secondary_cbuf_index &&
                   desc.secondary_cbuf_offset == existing.secondary_cbuf_offset &&
                   desc.secondary_shift_left == existing.secondary_shift_left &&
                   desc.secondary_is_dynamic == existing.secondary_is_dynamic &&
                   desc.secondary_mask == existing.secondary_mask &&
                   desc.size_shift == existing.size_shift &&
                   desc.handle_program == existing.handle_program;
        })};
        image_descriptors[index].is_written |= desc.is_written;
        image_descriptors[index].is_read |= desc.is_read;
        image_descriptors[index].is_integer |= desc.is_integer;
        image_descriptors[index].is_byte_addressed |= desc.is_byte_addressed;
        return index;
    }

private:
    template <typename Descriptors, typename Descriptor, typename Func>
    static u32 Add(Descriptors& descriptors, const Descriptor& desc, Func&& pred) {
        // TODO: Handle arrays
        const auto it{std::ranges::find_if(descriptors, pred)};
        if (it != descriptors.end()) {
            return static_cast<u32>(std::distance(descriptors.begin(), it));
        }
        descriptors.push_back(desc);
        return static_cast<u32>(descriptors.size()) - 1;
    }

    TextureBufferDescriptors& texture_buffer_descriptors;
    ImageBufferDescriptors& image_buffer_descriptors;
    TextureDescriptors& texture_descriptors;
    ImageDescriptors& image_descriptors;
};

void PatchImageSampleImplicitLod(IR::Block& block, IR::Inst& inst) {
    IR::IREmitter ir{block, IR::Block::InstructionList::s_iterator_to(inst)};
    const auto info{inst.Flags<IR::TextureInstInfo>()};
    const IR::Value coord(inst.Arg(1));
    const IR::Value handle(inst.Arg(0).IsEmpty() ? IR::Value{ir.Imm32(0)} : inst.Arg(0));
    const IR::U32 lod{ir.Imm32(0)};
    const IR::U1 skip_mips{ir.Imm1(true)};
    const IR::Value texture_size = ir.ImageQueryDimension(handle, lod, skip_mips, info);
    inst.SetArg(
        1, ir.CompositeConstruct(
               ir.FPMul(IR::F32(ir.CompositeExtract(coord, 0)),
                        ir.FPRecip(ir.ConvertUToF(32, 32, ir.CompositeExtract(texture_size, 0)))),
               ir.FPMul(IR::F32(ir.CompositeExtract(coord, 1)),
                        ir.FPRecip(ir.ConvertUToF(32, 32, ir.CompositeExtract(texture_size, 1))))));
}

bool IsPixelFormatSNorm(TexturePixelFormat pixel_format) {
    switch (pixel_format) {
    case TexturePixelFormat::A8B8G8R8_SNORM:
    case TexturePixelFormat::R8G8_SNORM:
    case TexturePixelFormat::R8_SNORM:
    case TexturePixelFormat::R16G16B16A16_SNORM:
    case TexturePixelFormat::R16G16_SNORM:
    case TexturePixelFormat::R16_SNORM:
        return true;
    default:
        return false;
    }
}

void PatchTexelFetch(IR::Block& block, IR::Inst& inst, TexturePixelFormat pixel_format) {
    const auto it{IR::Block::InstructionList::s_iterator_to(inst)};
    IR::IREmitter ir{block, IR::Block::InstructionList::s_iterator_to(inst)};
    auto get_max_value = [pixel_format]() -> float {
        switch (pixel_format) {
        case TexturePixelFormat::A8B8G8R8_SNORM:
        case TexturePixelFormat::R8G8_SNORM:
        case TexturePixelFormat::R8_SNORM:
            return 1.f / (std::numeric_limits<char>::max)();
        case TexturePixelFormat::R16G16B16A16_SNORM:
        case TexturePixelFormat::R16G16_SNORM:
        case TexturePixelFormat::R16_SNORM:
            return 1.f / (std::numeric_limits<short>::max)();
        default:
            throw InvalidArgument("Invalid texture pixel format");
        }
    };

    const IR::Value new_inst{&*block.PrependNewInst(it, inst)};
    const IR::F32 x(ir.CompositeExtract(new_inst, 0));
    const IR::F32 y(ir.CompositeExtract(new_inst, 1));
    const IR::F32 z(ir.CompositeExtract(new_inst, 2));
    const IR::F32 w(ir.CompositeExtract(new_inst, 3));
    const IR::F16F32F64 max_value(ir.Imm32(get_max_value()));
    const IR::Value converted =
        ir.CompositeConstruct(ir.FPMul(ir.ConvertSToF(32, 32, ir.BitCast<IR::U32>(x)), max_value),
                              ir.FPMul(ir.ConvertSToF(32, 32, ir.BitCast<IR::U32>(y)), max_value),
                              ir.FPMul(ir.ConvertSToF(32, 32, ir.BitCast<IR::U32>(z)), max_value),
                              ir.FPMul(ir.ConvertSToF(32, 32, ir.BitCast<IR::U32>(w)), max_value));
    inst.ReplaceUsesWith(converted);
}
} // Anonymous namespace

void TexturePass(Environment& env, IR::Program& program, const HostTranslateInfo& host_info) {
    // reset per-pass caches
    env.cbuf_word_cache.clear();
    env.handle_cache.clear();
    env.track_cache.clear();
    env.track_misses.clear();
    g_handle_programs = &program.info.handle_programs;
    g_program = &program;
    g_emission_order.reset();
    SCOPE_EXIT {
        g_handle_programs = nullptr;
        g_program = nullptr;
        g_emission_order.reset();
    };
    TextureInstVector to_replace;
    for (IR::Block* const block : program.post_order_blocks) {
        env.track_cache.clear();
        env.track_misses.clear();
        for (IR::Inst& inst : block->Instructions()) {
            if (!IsTextureInstruction(inst)) {
                continue;
            }
            to_replace.push_back(MakeInst(env, block, inst, host_info));
        }
    }
    // Sort instructions to visit textures by constant buffer index, then by offset. The ones
    // that share both stay in order: the numbers of their descriptors and the type of a size
    // query depend on it, and must not depend on the standard library.
    std::ranges::stable_sort(to_replace, [](const auto& a, const auto& b) {
        if (a.cbuf.index != b.cbuf.index) return a.cbuf.index < b.cbuf.index;
        if (a.cbuf.offset != b.cbuf.offset) return a.cbuf.offset < b.cbuf.offset;
        return a.cbuf.handle_program < b.cbuf.handle_program;
    });
    // Storage images have no fixed pixel format with a draw-time handle
    // program. Reject before publishing any partial sampled descriptor.
    for (const TextureInst& texture_inst : to_replace) {
        const auto opcode = IndexedInstruction(*texture_inst.inst);
        if (IsStorageImageOpcode(opcode) && !IsAttributeHandle(texture_inst.cbuf) &&
            texture_inst.cbuf.handle_program != ~0U) {
            throw NotImplementedException(
                "Texture pixel format is unknown for a draw-time handle program");
        }
    }
    Descriptors descriptors{
        program.info.texture_buffer_descriptors,
        program.info.image_buffer_descriptors,
        program.info.texture_descriptors,
        program.info.image_descriptors,
    };
    const u32 sampled_dynamic_cap = DynamicSampledTextureCap(program.info, host_info, DynamicSampledTextureArrayCount(env, to_replace));
    // Format classification belongs to the complete resolved TIC handle,
    // not merely its first CBUF word (separate sampler/shift can differ).
    std::optional<u32> last_format_handle;
    bool last_is_integer{false};
    const auto is_texture_pixel_format_integer{[&](const ConstBufferAddr& cbuf_addr) {
        if (IsAttributeHandle(cbuf_addr)) {
            return false;
        }
        if (cbuf_addr.handle_program != ~0U) {
            throw NotImplementedException(
                "Texture pixel format is unknown for a draw-time handle program");
        }
        const u32 handle = GetTextureHandleCached(env, cbuf_addr);
        if (!last_format_handle || *last_format_handle != handle) {
            last_is_integer = env.IsTexturePixelFormatInteger(handle);
            last_format_handle = handle;
        }
        return last_is_integer;
    }};
    for (TextureInst& texture_inst : to_replace) {
        // TODO: Handle arrays
        IR::Inst* const inst{texture_inst.inst};
        inst->ReplaceOpcode(IndexedInstruction(*inst));

        const auto& cbuf{texture_inst.cbuf};
        auto flags{inst->Flags<IR::TextureInstInfo>()};
        bool is_multisample{false};
        bool is_rect_sample{false};
        switch (inst->GetOpcode()) {
        case IR::Opcode::ImageQueryDimensions:
            flags.type.Assign(ResolvedTextureType(env, texture_inst, inst->GetOpcode()));
            inst->SetFlags(flags);
            break;
        case IR::Opcode::ImageSampleImplicitLod:
            if (flags.type != TextureType::Color2D || cbuf.handle_program != ~0U) {
                break;
            }
            is_rect_sample = ReadTextureTypeCached(env, cbuf) == TextureType::Color2DRect;
            break;
        case IR::Opcode::ImageFetch:
            if (flags.type == TextureType::Color2D || flags.type == TextureType::Color2DRect ||
                flags.type == TextureType::ColorArray2D) {
                is_multisample = !inst->Arg(4).IsEmpty();
            } else {
                inst->SetArg(4, IR::U32{});
            }
            // Keep the 1D/2D mismatch robustness policy; only a bound buffer changes the type.
            flags.type.Assign(ResolvedTextureType(env, texture_inst, inst->GetOpcode()));
            break;
        default:
            break;
        }
        u32 index;
        u32 size_shift = cbuf.count > 1 ? DynamicDescriptorSizeShift(cbuf.dynamic_offset) : DESCRIPTOR_SIZE_SHIFT;
        u32 count = cbuf.count;
        switch (inst->GetOpcode()) {
        case IR::Opcode::ImageRead:
        case IR::Opcode::ImageAtomicIAdd32:
        case IR::Opcode::ImageAtomicSMin32:
        case IR::Opcode::ImageAtomicUMin32:
        case IR::Opcode::ImageAtomicSMax32:
        case IR::Opcode::ImageAtomicUMax32:
        case IR::Opcode::ImageAtomicInc32:
        case IR::Opcode::ImageAtomicDec32:
        case IR::Opcode::ImageAtomicAnd32:
        case IR::Opcode::ImageAtomicOr32:
        case IR::Opcode::ImageAtomicXor32:
        case IR::Opcode::ImageAtomicExchange32:
        case IR::Opcode::ImageWrite: {
            const bool is_written{inst->GetOpcode() != IR::Opcode::ImageRead};
            const bool is_read{inst->GetOpcode() != IR::Opcode::ImageWrite};
            const bool byte_address{flags.image_byte_address != 0};
            if (byte_address) {
                if (!env.HasNativeInstructions() || env.ShaderStage() != Stage::Compute ||
                    inst->GetOpcode() != IR::Opcode::ImageWrite ||
                    flags.image_format != ImageFormat::R32_UINT ||
                    flags.type != TextureType::Color2D || count != 1 || IsAttributeHandle(cbuf) ||
                    cbuf.handle_program != ~0U) {
                    throw NotImplementedException("Byte-addressed image store descriptor mode");
                }
                const auto pixel_format{ReadTexturePixelFormatCached(env, cbuf)};
                const auto texture_type{ReadTextureTypeCached(env, cbuf)};
                const bool packed_r16 = host_info.support_byte_addressed_r16 &&
                    pixel_format == TexturePixelFormat::R16_FLOAT;
                if ((!IsByteAddressed32BitColorFormat(pixel_format) && !packed_r16) ||
                    (texture_type != TextureType::Color2D && texture_type != TextureType::Color2DRect)) {
                    throw NotImplementedException("Byte-addressed B32 image store format or type");
                }
                IR::IREmitter ir{*texture_inst.block,
                                 IR::Block::InstructionList::s_iterator_to(*inst)};
                const auto coords{inst->Arg(1)};
                const IR::U32 x{ir.CompositeExtract(coords, 0)};
                const IR::U32 y{ir.CompositeExtract(coords, 1)};
                inst->SetArg(1, ir.CompositeConstruct(ir.ShiftRightArithmetic(x, ir.Imm32(2)), y));
            }
            const bool is_integer{byte_address || is_texture_pixel_format_integer(cbuf)};
            if (flags.type == TextureType::Buffer) {
                index = descriptors.Add(ImageBufferDescriptor{
                    .format = flags.image_format,
                    .is_written = is_written,
                    .is_read = is_read,
                    .is_integer = is_integer,
                    .cbuf_index = cbuf.index,
                    .cbuf_offset = cbuf.offset,
                    .count = count,
                    .size_shift = size_shift,
                    .shift_left = cbuf.shift_left,
                    .primary_mask = cbuf.primary_mask,
                    .literal_bits = cbuf.literal_bits,
                    .handle_program = cbuf.handle_program,
                    .has_secondary = cbuf.has_secondary,
                    .secondary_cbuf_index = cbuf.secondary_index,
                    .secondary_cbuf_offset = cbuf.secondary_offset,
                    .secondary_shift_left = cbuf.secondary_shift_left,
                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,
                    .secondary_mask = cbuf.secondary_mask,
                });
            } else {
                index = descriptors.Add(ImageDescriptor{
                    .type = flags.type,
                    .format = flags.image_format,
                    .is_written = is_written,
                    .is_read = is_read,
                    .is_integer = is_integer,
                    .is_byte_addressed = byte_address,
                    .cbuf_index = cbuf.index,
                    .cbuf_offset = cbuf.offset,
                    .count = count,
                    .size_shift = size_shift,
                    .shift_left = cbuf.shift_left,
                    .primary_mask = cbuf.primary_mask,
                    .literal_bits = cbuf.literal_bits,
                    .handle_program = cbuf.handle_program,
                    .has_secondary = cbuf.has_secondary,
                    .secondary_cbuf_index = cbuf.secondary_index,
                    .secondary_cbuf_offset = cbuf.secondary_offset,
                    .secondary_shift_left = cbuf.secondary_shift_left,
                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,
                    .secondary_mask = cbuf.secondary_mask,
                });
            }
            break;
        }
        default:
            if (flags.type == TextureType::Buffer) {
                index = descriptors.Add(TextureBufferDescriptor{
                    .has_secondary = cbuf.has_secondary,
                    .cbuf_index = cbuf.index,
                    .cbuf_offset = cbuf.offset,
                    .shift_left = cbuf.shift_left,
                    .secondary_cbuf_index = cbuf.secondary_index,
                    .secondary_cbuf_offset = cbuf.secondary_offset,
                    .secondary_shift_left = cbuf.secondary_shift_left,
                    .count = count,
                    .size_shift = size_shift,
                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,
                    .primary_mask = cbuf.primary_mask,
                    .secondary_mask = cbuf.secondary_mask,
                    .literal_bits = cbuf.literal_bits,
                    .handle_program = cbuf.handle_program,
                });
            } else {
                count = std::min(count, sampled_dynamic_cap);
                // Depth-compare sampling returns floating-point values in Vulkan even when the
                // TIC format itself is integer or unknown. Never build an integer sampled image.
                const bool is_integer{flags.is_depth == 0 && cbuf.handle_program == ~0U &&
                                      is_texture_pixel_format_integer(cbuf)};
                index = descriptors.Add(TextureDescriptor{
                    .type = flags.type,
                    .is_depth = flags.is_depth != 0,
                    .is_multisample = is_multisample,
                    .is_integer = is_integer,
                    .has_secondary = cbuf.has_secondary,
                    .cbuf_index = cbuf.index,
                    .cbuf_offset = cbuf.offset,
                    .shift_left = cbuf.shift_left,
                    .secondary_cbuf_index = cbuf.secondary_index,
                    .secondary_cbuf_offset = cbuf.secondary_offset,
                    .secondary_shift_left = cbuf.secondary_shift_left,
                    .count = count,
                    .size_shift = size_shift,
                    .secondary_is_dynamic = cbuf.secondary_is_dynamic,
                    .primary_mask = cbuf.primary_mask,
                    .secondary_mask = cbuf.secondary_mask,
                    .literal_bits = cbuf.literal_bits,
                    .handle_program = cbuf.handle_program,
                });
                flags.is_integer.Assign(is_integer ? 1 : 0);
            }
            break;
        }
        flags.descriptor_index.Assign(index);
        inst->SetFlags(flags);

        if (count == 0) {
            throw NotImplementedException("Texture descriptor array has no elements");
        }
        if (count > 1) {
            const auto insert_point{IR::Block::InstructionList::s_iterator_to(*inst)};
            IR::IREmitter ir{*texture_inst.block, insert_point};
            const IR::U32 shift{ir.Imm32(size_shift)};
            inst->SetArg(0, ir.UMin(ir.ShiftRightLogical(cbuf.dynamic_offset, shift), ir.Imm32(count - 1)));
        } else {
            inst->SetArg(0, IR::Value{});
        }

        // The size query must use the final descriptor and the same array element.
        if (is_rect_sample) {
            PatchImageSampleImplicitLod(*texture_inst.block, *inst);
        }

        if (!host_info.support_snorm_render_buffer && inst->GetOpcode() == IR::Opcode::ImageFetch &&
            flags.type == TextureType::Buffer) {
            const auto pixel_format = ReadTexturePixelFormatCached(env, cbuf);
            if (IsPixelFormatSNorm(pixel_format)) {
                PatchTexelFetch(*texture_inst.block, *texture_inst.inst, pixel_format);
            }
        }
    }
}

namespace {
// Count the final reflected layout, after NVN storage reflection and dual
// vertex merging. Uniform texel buffers cannot be shortened by this pass.
struct SampledBudget {
    u64 samplers{};
    u64 sampled{};
    u64 resources{};
};

// Keep the full reflection identity, including handle algebra and image type.
// Two distinct arrays can become identical only after applying the host cap.
TextureDescriptors CappedSampledDescriptors(const TextureDescriptors& input, u32 cap,
                                           std::vector<u32>* remap = nullptr) {
    TextureDescriptors result;
    if (remap) {
        remap->clear();
        remap->reserve(input.size());
    }
    for (auto desc : input) {
        desc.count = (std::min)(desc.count, cap);
        const auto it = std::ranges::find(result, desc);
        const u32 index = static_cast<u32>(std::distance(result.begin(), it));
        if (it == result.end()) {
            result.push_back(desc);
        }
        if (remap) {
            remap->push_back(index);
        }
    }
    return result;
}

SampledBudget MeasureSampledBudget(const IR::Program& program, u32 cap) {
    const auto& info = program.info;
    SampledBudget result{};
    const auto& textures = info.texture_descriptors;
    if (std::ranges::any_of(textures, [cap](const auto& desc) { return desc.count > cap; })) {
        const auto capped = CappedSampledDescriptors(textures, cap);
        for (const auto& desc : capped) result.samplers += desc.count;
    } else {
        for (const auto& desc : textures) result.samplers += desc.count;
    }
    result.sampled = result.samplers + NumDescriptors(info.texture_buffer_descriptors);
    result.resources = result.sampled + NumDescriptors(info.constant_buffer_descriptors) +
                       NumDescriptors(info.storage_buffers_descriptors) +
                       NumDescriptors(info.image_buffer_descriptors) +
                       NumDescriptors(info.image_descriptors);
    return result;
}

bool IsSampledTextureAccess(IR::Opcode opcode) {
    switch (opcode) {
    case IR::Opcode::ImageSampleImplicitLod:
    case IR::Opcode::ImageSampleExplicitLod:
    case IR::Opcode::ImageSampleDrefImplicitLod:
    case IR::Opcode::ImageSampleDrefExplicitLod:
    case IR::Opcode::ImageGather:
    case IR::Opcode::ImageGatherDref:
    case IR::Opcode::ImageFetch:
    case IR::Opcode::ImageQueryDimensions:
    case IR::Opcode::ImageQueryLod:
    case IR::Opcode::ImageGradient:
        return true;
    default:
        return false;
    }
}

void ApplySampledArrayCap(IR::Program& program, u32 cap) {
    auto& descs = program.info.texture_descriptors;
    boost::container::small_vector<bool, 16> shrunk(descs.size());
    bool changed{};
    for (size_t i = 0; i < descs.size(); ++i) {
        if (descs[i].count > cap) {
            descs[i].count = cap;
            shrunk[i] = true;
            changed = true;
        }
    }
    if (!changed) return;
    // Clamp all original bindings before remapping any descriptor indices.
    // The rescaling pass and reflection must receive the same final layout.
    for (IR::Block* block : program.post_order_blocks) {
        for (IR::Inst& inst : block->Instructions()) {
            if (!IsSampledTextureAccess(inst.GetOpcode())) continue;
            const auto flags = inst.Flags<IR::TextureInstInfo>();
            if (flags.type == TextureType::Buffer) continue;
            const u32 index = flags.descriptor_index.Value();
            if (index >= descs.size())
                throw NotImplementedException("Invalid sampled descriptor index");
            if (!shrunk[index]) continue;
            if (descs[index].count == 0)
                throw NotImplementedException("Sampled descriptor array has no elements");
            if (descs[index].count == 1) {
                inst.SetArg(0, IR::Value{});
            } else {
                if (inst.Arg(0).IsEmpty())
                    throw NotImplementedException("Missing sampled array element");
                IR::IREmitter ir{*block, IR::Block::InstructionList::s_iterator_to(inst)};
                inst.SetArg(0, ir.UMin(IR::U32{inst.Arg(0)}, ir.Imm32(descs[index].count - 1)));
            }
        }
    }

    JoinedTextureDescriptors indices;
    auto merged = CappedSampledDescriptors(descs, cap, &indices.textures);
    if (merged.size() == descs.size()) return;
    // The existing dual-vertex remapper also updates IsTextureScaled. Keep
    // texel buffers and storage images on their original binding indices.
    const auto identity = [](std::vector<u32>& map, size_t count) {
        map.reserve(count);
        for (size_t i = 0; i < count; ++i) map.push_back(static_cast<u32>(i));
    };
    identity(indices.texture_buffers, program.info.texture_buffer_descriptors.size());
    identity(indices.image_buffers, program.info.image_buffer_descriptors.size());
    identity(indices.images, program.info.image_descriptors.size());
    RemapTextureDescriptors(program, indices);
    descs = std::move(merged);
}
} // Anonymous namespace

void LimitPipelineSampledTextureArrays(std::span<IR::Program* const> programs,
                                      const HostTranslateInfo& host_info) {
    HostTranslateInfo limits{host_info};
    limits.ApplyDescriptorLimitPolicy();
    // Reject over-budget fixed storage bindings before emitting any stage.
    // Vertex A/B has already been merged; count flattened array elements.
    const u32 stage_limit = limits.StorageBufferLimit(static_cast<u32>(Info::MAX_SSBOS));
    u64 total_storage{};
    for (const auto* program : programs) {
        u32 stage_storage{};
        for (const auto& desc : program->info.storage_buffers_descriptors) {
            if (desc.count == 0 || desc.count > stage_limit - stage_storage) {
                throw NotImplementedException("Storage descriptors exceed shader stage capacity");
            }
            stage_storage += desc.count;
        }
        total_storage += stage_storage;
        if (total_storage > limits.max_descriptor_set_storage_buffers) {
            throw NotImplementedException("Storage descriptors exceed shader pipeline capacity");
        }
    }
    // Pick the largest uniform cap that fits the final deduplicated layout.
    // Smaller arrays retain their full length; fixed resources and texel/storage arrays are untouched.
    const auto fits = [&](u32 cap) {
        u64 samplers{}, sampled{};
        for (const auto* program : programs) {
            const auto budget = MeasureSampledBudget(*program, cap);
            if (budget.samplers > limits.max_per_stage_descriptor_samplers ||
                budget.sampled > limits.max_per_stage_descriptor_sampled_images ||
                budget.resources > limits.max_per_stage_resources)
                return false;
            samplers += budget.samplers;
            sampled += budget.sampled;
        }
        return samplers <= limits.max_descriptor_set_samplers &&
               sampled <= limits.max_descriptor_set_sampled_images;
    };
    constexpr u32 unlimited = (std::numeric_limits<u32>::max)();
    if (fits(unlimited)) return;
    if (!fits(1))
        throw NotImplementedException("Fixed descriptors exceed Vulkan sampler/image/resource limits");
    u32 low = 1, high = unlimited;
    while (low < high) {
        const u32 mid = low + (high - low) / 2 + 1;
        if (fits(mid)) low = mid;
        else high = mid - 1;
    }
    for (auto* program : programs) ApplySampledArrayCap(*program, low);
}

void LimitSampledTextureArrays(IR::Program& program, const HostTranslateInfo& host_info) {
    IR::Program* ptr = &program;
    LimitPipelineSampledTextureArrays(std::span<IR::Program* const>{&ptr, 1}, host_info);
}

JoinedTextureDescriptors JoinTextureInfo(Info& base, Info& source) {
    // The handle programs of source join those of base (once each), and the joined
    // descriptors refer to them at their new index.
    std::vector<u32> program_index(source.handle_programs.size(), ~0U);
    for (size_t program = 0; program < source.handle_programs.size(); ++program) {
        auto& code{source.handle_programs[program]};
        auto it{std::ranges::find(base.handle_programs, code)};
        if (it == base.handle_programs.end()) {
            base.handle_programs.push_back(std::move(code));
            it = base.handle_programs.end() - 1;
        }
        program_index[program] = static_cast<u32>(it - base.handle_programs.begin());
    }
    Descriptors descriptors{
        base.texture_buffer_descriptors,
        base.image_buffer_descriptors,
        base.texture_descriptors,
        base.image_descriptors,
    };
    JoinedTextureDescriptors joined;
    const auto add = [&](auto desc, std::vector<u32>& indices) {
        if (desc.handle_program != ~0U) {
            if (desc.handle_program >= program_index.size() ||
                program_index[desc.handle_program] == ~0U) {
                throw NotImplementedException("Unresolved dual vertex handle program");
            }
            desc.handle_program = program_index[desc.handle_program];
        }
        indices.push_back(descriptors.Add(desc));
    };
    for (const auto& desc : source.texture_buffer_descriptors) {
        add(desc, joined.texture_buffers);
    }
    for (const auto& desc : source.image_buffer_descriptors) {
        add(desc, joined.image_buffers);
    }
    for (const auto& desc : source.texture_descriptors) {
        add(desc, joined.textures);
    }
    for (const auto& desc : source.image_descriptors) {
        add(desc, joined.images);
    }
    return joined;
}

void RemapTextureDescriptors(IR::Program& program, const JoinedTextureDescriptors& descriptors) {
    const auto remap = [](const std::vector<u32>& indices, u32 index) {
        if (index >= indices.size()) {
            throw NotImplementedException("Unresolved dual vertex image binding");
        }
        return indices[index];
    };
    const auto is_sampled = [](IR::Opcode opcode) {
        switch (opcode) {
        case IR::Opcode::ImageSampleImplicitLod:
        case IR::Opcode::ImageSampleExplicitLod:
        case IR::Opcode::ImageSampleDrefImplicitLod:
        case IR::Opcode::ImageSampleDrefExplicitLod:
        case IR::Opcode::ImageGather:
        case IR::Opcode::ImageGatherDref:
        case IR::Opcode::ImageFetch:
        case IR::Opcode::ImageQueryDimensions:
        case IR::Opcode::ImageQueryLod:
        case IR::Opcode::ImageGradient:
            return true;
        default:
            return false;
        }
    };
    for (IR::Block* const block : program.post_order_blocks) {
        for (IR::Inst& inst : block->Instructions()) {
            const auto opcode = inst.GetOpcode();
            if (opcode == IR::Opcode::IsTextureScaled || opcode == IR::Opcode::IsImageScaled) {
                const auto& indices = opcode == IR::Opcode::IsTextureScaled
                                          ? descriptors.textures : descriptors.images;
                if (!inst.Arg(0).IsImmediate()) {
                    throw NotImplementedException("Unresolved dual vertex rescaling binding");
                }
                inst.SetArg(0, IR::Value{remap(indices, inst.Arg(0).U32())});
                continue;
            }
            const bool image = IsStorageImageOpcode(opcode);
            if (!image && !is_sampled(opcode)) {
                continue;
            }
            auto flags = inst.Flags<IR::TextureInstInfo>();
            const bool buffer = flags.type == TextureType::Buffer;
            const auto& indices = image ? (buffer ? descriptors.image_buffers : descriptors.images)
                                        : (buffer ? descriptors.texture_buffers : descriptors.textures);
            flags.descriptor_index.Assign(remap(indices, flags.descriptor_index));
            inst.SetFlags(flags);
        }
    }
}

} // namespace Shader::Optimization
