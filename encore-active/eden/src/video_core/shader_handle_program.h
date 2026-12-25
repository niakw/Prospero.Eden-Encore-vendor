// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <type_traits>

#include "common/common_types.h"
#include "shader_recompiler/shader_info.h"
#include "video_core/memory_manager.h"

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
