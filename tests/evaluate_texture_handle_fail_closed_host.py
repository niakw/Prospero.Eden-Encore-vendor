#!/usr/bin/env python3
"""Exercise the exact EvaluateTextureHandle entry point with malformed programs.

A missing, truncated, or stack-imbalanced program must return an out-of-range
raw handle (~0U), never a valid TIC/TSC zero. The test extracts the maintained
C++ functions and compiles them with a minimal Info/Memory stub.
"""
import pathlib
import re
import subprocess
import tempfile

root = pathlib.Path(__file__).resolve().parents[1]
handle = (root / "encore-active/eden/src/video_core/shader_handle_program.h").read_text()
info = (root / "encore-active/eden/src/shader_recompiler/shader_info.h").read_text()
ops = info[info.index("enum class HandleOp"):info.index("/// How many values EvaluateHandleProgram")]
program = info[info.index("/// How many values EvaluateHandleProgram"):
               info.index("} // namespace Shader", info.index("EvaluateHandleProgram"))]
resolver = handle[handle.index("template <typename CbufAddress>"):
                  handle.index("/// The address of storage buffer")]
storage = handle[handle.index("template <typename Memory, typename CbufAddress>\nGPUVAddr StorageBufferBase"):
                 handle.index("// BEGIN handle program TIC guard")]
evaluate = handle[handle.index("template <typename Memory, typename CbufAddress>\nu32 EvaluateTextureHandle"):
                  handle.index("} // namespace VideoCommon")]
assert "constexpr u32 failed_handle = ~u32{0};" in evaluate
assert ".value_or(failed_handle);" in evaluate
assert "return 0U;" not in evaluate
cpp = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>
#include <vector>
#define YUZU_NO_INLINE __attribute__((noinline))
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s32 = std::int32_t;
using GPUVAddr = u64;
using CbufBinding = void;
namespace Shader {
struct StorageBufferDescriptor {
    u32 cbuf_index{};
    u32 cbuf_offset{};
};
struct Info {
    std::vector<StorageBufferDescriptor> storage_buffers_descriptors;
    std::vector<std::vector<u32>> handle_programs;
};
""" + ops + program + r"""
}
namespace VideoCommon {
template <typename T> struct Binding { operator T() const { return 0; } };
""" + resolver + storage + evaluate + r"""
}
struct Memory {
    template <typename T> T Read(GPUVAddr) const { return T{0x1234}; }
};
int main() {
    using namespace VideoCommon;
    Shader::Info info{};
    Memory mem{};
    const auto no_cbuf = [](u32) { return GPUVAddr{0}; };
    // Missing program index.
    assert(EvaluateTextureHandle(info, 0, mem, no_cbuf, 256) == ~u32{0});
    // Empty program.
    info.handle_programs.push_back({});
    assert(EvaluateTextureHandle(info, 0, mem, no_cbuf, 256) == ~u32{0});
    // Unknown opcode.
    info.handle_programs.push_back({0xFFFFFFFFU});
    assert(EvaluateTextureHandle(info, 1, mem, no_cbuf, 256) == ~u32{0});
    // Too many stack values.
    info.handle_programs.push_back({0, 0x11U, 0, 0x22U});
    assert(EvaluateTextureHandle(info, 2, mem, no_cbuf, 256) == ~u32{0});
    // Out-of-range Tee slot.
    info.handle_programs.push_back({0, 0x11U, 30, 9999U});
    assert(EvaluateTextureHandle(info, 3, mem, no_cbuf, 256) == ~u32{0});
    // A valid program still returns its computed value.
    info.handle_programs.push_back({0, 0xCAFEBABEU});
    assert(EvaluateTextureHandle(info, 4, mem, no_cbuf, 256) == 0xCAFEBABEU);
}
"""
with tempfile.TemporaryDirectory() as temp:
    temp = pathlib.Path(temp)
    (temp / "test.cpp").write_text(cpp)
    subprocess.run(["c++", "-std=c++20", "-O2", "-Wall", "-Wextra",
                    str(temp / "test.cpp"), "-o", str(temp / "test")], check=True)
    subprocess.run([str(temp / "test")], check=True)
print("EVALUATE_TEXTURE_HANDLE_FAIL_CLOSED_HOST_PASS missing=1 malformed=4 valid=1")
