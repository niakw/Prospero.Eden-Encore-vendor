// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "shader_recompiler/backend/spirv/emit_spirv_instructions.h"
#include "shader_recompiler/backend/spirv/spirv_emit_context.h"

namespace Shader::Backend::SPIRV {
namespace {
void MemoryBarrier(EmitContext& ctx, spv::Scope scope) {
    const auto semantics{
        spv::MemorySemanticsMask::AcquireRelease | spv::MemorySemanticsMask::UniformMemory |
        spv::MemorySemanticsMask::WorkgroupMemory | spv::MemorySemanticsMask::AtomicCounterMemory |
        spv::MemorySemanticsMask::ImageMemory};
    ctx.OpMemoryBarrier(ctx.Const(static_cast<u32>(scope)), ctx.Const(static_cast<u32>(semantics)));
}

/// The memory scope of a workgroup barrier. Vulkan allows the Workgroup memory scope in compute,
/// task and mesh programs; tessellation control programs would need the Vulkan memory model, and
/// the other stages have no workgroup. Elsewhere the device scope, which every stage allows,
/// orders at least as much.
spv::Scope WorkgroupMemoryScope(const EmitContext& ctx) {
    switch (ctx.stage) {
    case Stage::Compute:
    case Stage::Task:
    case Stage::Mesh:
        return spv::Scope::Workgroup;
    default:
        return spv::Scope::Device;
    }
}
} // Anonymous namespace

void EmitBarrier(EmitContext& ctx) {
    const auto execution{spv::Scope::Workgroup};
    if (ctx.stage == Stage::TessellationControl && !ctx.requires_coherent_global_memory &&
        !ctx.requires_coherent_image_memory) {
        // A tessellation control program's barrier orders its outputs by itself: writes to Output
        // variables before it are visible to every invocation of the patch after it. With no
        // other memory to order, it needs no memory semantics, as glslang emits for barrier().
        const Id invocation{ctx.Const(static_cast<u32>(spv::Scope::Invocation))};
        ctx.OpControlBarrier(ctx.Const(static_cast<u32>(execution)), invocation, ctx.u32_zero_value);
        return;
    }
    const auto memory{WorkgroupMemoryScope(ctx)};
    auto memory_semantics{spv::MemorySemanticsMask::AcquireRelease |
                          spv::MemorySemanticsMask::WorkgroupMemory};
    if (ctx.requires_coherent_global_memory) {
        memory_semantics = memory_semantics | spv::MemorySemanticsMask::UniformMemory;
    }
    if (ctx.requires_coherent_image_memory) {
        memory_semantics = memory_semantics | spv::MemorySemanticsMask::ImageMemory;
    }
    ctx.OpControlBarrier(ctx.Const(static_cast<u32>(execution)),
                         ctx.Const(static_cast<u32>(memory)),
                         ctx.Const(static_cast<u32>(memory_semantics)));
}

void EmitWorkgroupMemoryBarrier(EmitContext& ctx) {
    MemoryBarrier(ctx, WorkgroupMemoryScope(ctx));
}

void EmitDeviceMemoryBarrier(EmitContext& ctx) {
    MemoryBarrier(ctx, spv::Scope::Device);
}

} // namespace Shader::Backend::SPIRV
