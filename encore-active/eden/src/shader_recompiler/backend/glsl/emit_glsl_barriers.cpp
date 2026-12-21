// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "shader_recompiler/backend/glsl/emit_glsl_instructions.h"
#include "shader_recompiler/backend/glsl/glsl_emit_context.h"
#include "shader_recompiler/shader_info.h"

namespace Shader::Backend::GLSL {
namespace {
/// GLSL has groupMemoryBarrier() only in compute programs. Elsewhere a program has no workgroup to
/// order memory for, and memoryBarrier(), which every stage has, orders at least as much.
const char* WorkgroupMemoryBarrier(const EmitContext& ctx) {
    return ctx.stage == Stage::Compute ? "groupMemoryBarrier();" : "memoryBarrier();";
}
} // Anonymous namespace

void EmitBarrier(EmitContext& ctx) {
    if (ctx.info.requires_coherent_global_memory) {
        ctx.Add(WorkgroupMemoryBarrier(ctx));
    }
    ctx.Add("barrier();");
}

void EmitWorkgroupMemoryBarrier(EmitContext& ctx) {
    ctx.Add(WorkgroupMemoryBarrier(ctx));
}

void EmitDeviceMemoryBarrier(EmitContext& ctx) {
    ctx.Add("memoryBarrier();");
}
} // namespace Shader::Backend::GLSL
