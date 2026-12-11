#!/usr/bin/env python3
"""Exercise real Ampere ISA admission and F16 FRND lowering.

Lichii nx2 #3362 / 2026-12-10: observed NS2 graphics half-precision
FRND register instructions. This is a source-integrated host test,
not a new gameplay/PS5 certification or a text-only mock.
"""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = root / "encore-active/eden/src"

code = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <vector>
#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/frontend/ampere/probe.h"

using Shader::Ampere::Instruction;
using Shader::Ampere::LowerToMaxwell;
using Shader::Ampere::ProbeProgram;
using Shader::Ampere::ProbeStatus;

constexpr Instruction EXIT{{0x0000794dU, 0, 0x03800000U, 0}};
constexpr Instruction HALF{{0x000e7307U, 0x00000006U, 0x00100800U, 0x001e3000U}};

bool admitted(const Instruction& insn) {
    std::array<std::uint8_t, 16> bytes{};
    for (unsigned w=0; w<4; ++w)
        for (unsigned byte=0; byte<4; ++byte)
            bytes[w*4+byte]=static_cast<std::uint8_t>(insn.words[w] >> (byte*8));
    return ProbeProgram(bytes).status == ProbeStatus::Recognized;
}
std::uint64_t f2f(const auto& lowered) {
    for (auto value : lowered.instructions)
        if ((value >> 48) == 0x5ca8U) return value;
    return 0;
}
int main() {
    // All four FRND.F16 modes preserve the exact Maxwell F16/F16
    // formats, the rounding selector and the independent .H1 bit.
    for (unsigned mode=0; mode<4; ++mode) {
        auto low=HALF;
        low.words[2]=0x00100800U | (mode << 14);
        auto high=low;
        high.words[1] |= 0x10000000U;
        assert(admitted(low) && admitted(high));
        const auto lo=LowerToMaxwell(std::array{low,EXIT});
        const auto hi=LowerToMaxwell(std::array{high,EXIT});
        assert(lo && hi);
        const auto a=f2f(lo), b=f2f(hi);
        assert(a && b);
        assert(((a >> 8) & 3U) == 1U);
        assert(((a >> 10) & 3U) == 1U);
        assert(((a >> 39) & 0xfU) == 8U + mode);
        assert((a ^ b) == (1ULL << 41));
    }

    // Existing FRND.F32 route must retain F32/F32.
    auto f32=HALF;
    // F32 destination is bits 75..76 == 2 (word2 bit12), not the
    // F16 destination bit11 used by the half-precision witness above.
    f32.words[2]=0x00201000U;
    assert(admitted(f32));
    const auto f32_program=LowerToMaxwell(std::array{f32,EXIT});
    assert(f32_program);
    const auto old_word=f2f(f32_program);
    assert(old_word);
    assert(((old_word >> 8) & 3U)==2U);
    assert(((old_word >> 10) & 3U)==2U);

    // Probe and lowering remain strict for unreviewed .H2, F32.H1,
    // unrelated instruction words, and non-GPR half sources.
    auto h2=HALF;
    h2.words[1] |= 0x20000000U;
    assert(!admitted(h2));
    assert(!LowerToMaxwell(std::array{h2,EXIT}));

    auto f32_h1=f32;
    f32_h1.words[1] |= 0x10000000U;
    assert(admitted(f32_h1));
    assert(!LowerToMaxwell(std::array{f32_h1,EXIT}));

    auto foreign=HALF;
    foreign.words[2] |= 1U;
    assert(!admitted(foreign));
    assert(!LowerToMaxwell(std::array{foreign,EXIT}));

    auto non_gpr=HALF;
    non_gpr.words[1] |= 0x00000100U;
    assert(!admitted(non_gpr));
    assert(!LowerToMaxwell(std::array{non_gpr,EXIT}));
}
"""

with tempfile.TemporaryDirectory(prefix="ns2-frnd-f16-") as td:
    dest = Path(td)
    (dest / "test.cpp").write_text(code)
    cmd = [
        os.environ.get("CXX", "c++"), "-std=c++20", "-O2",
        "-Wall", "-Wextra", "-Werror", "-pedantic",
        "-fsanitize=undefined", "-fno-sanitize-recover=all",
        "-I", str(src), "-I", str(root / "sources/eden/src"),
        str(dest / "test.cpp"),
        str(src / "shader_recompiler/frontend/ampere/probe.cpp"),
        "-o", str(dest / "test"),
    ]
    compiled = subprocess.run(cmd, text=True, capture_output=True, timeout=90)
    if compiled.returncode:
        raise RuntimeError("real FRND/ISA compilation failed:\n"
                           + compiled.stdout + compiled.stderr)
    run = subprocess.run([str(dest / "test")], text=True, capture_output=True, timeout=30)
    if run.returncode:
        raise RuntimeError("real FRND/ISA assertion failure:\n"
                           + run.stdout + run.stderr)
print("NS2_AMPERE_FRND_F16_HOST_PASS half_modes=4 half_sources=H0_H1 "
      "f32_preserved=1 forbidden_modes=4 ps5=unverified")
