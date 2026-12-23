#!/usr/bin/env python3
"""Real Ampere F2F.F32.F16 high-half regression using the production probe and lowerer.

The positive instruction is the 16-byte source captured from NS2 Chocolate Doom
on Lavapipe, not a synthetic permissive opcode. Preserve the F2F source-mode
failure for unreviewed selector values and non-widening conversions.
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
constexpr Instruction DOOM_HIGH{{0x00017304U, 0x10000001U,
                                 0x00101000U, 0x001e0200U}};

std::vector<std::uint8_t> encode(const Instruction& insn) {
    std::vector<std::uint8_t> bytes;
    for (const auto word : insn.words)
        for (unsigned shift = 0; shift < 32; shift += 8)
            bytes.push_back(static_cast<std::uint8_t>(word >> shift));
    return bytes;
}
bool recognized(const Instruction& insn) {
    const auto bytes = encode(insn);
    return ProbeProgram(bytes).status == ProbeStatus::Recognized;
}
std::uint64_t maxwell_f2f(const auto& lowered) {
    for (std::uint64_t insn : lowered.instructions)
        if ((insn & 0xffff000000000000ULL) == 0x5ca8000000000000ULL)
            return insn;
    return 0;
}
int main() {
    Instruction high = DOOM_HIGH;
    Instruction low = DOOM_HIGH;
    low.words[1] &= ~0x10000000U;
    assert(recognized(high) && recognized(low));

    const auto h = LowerToMaxwell(std::array{high, EXIT});
    const auto l = LowerToMaxwell(std::array{low, EXIT});
    assert(h && l);
    const auto h_f2f = maxwell_f2f(h);
    const auto l_f2f = maxwell_f2f(l);
    assert(h_f2f && l_f2f);
    assert((h_f2f ^ l_f2f) == (1ULL << 41));
    assert((h_f2f & (1ULL << 41)) && !(l_f2f & (1ULL << 41)));

    // SM70 field 60..61 == 2 is not a reviewed F16 source selection.
    Instruction unreviewed = high;
    unreviewed.words[1] = 0x20000001U;
    assert(!recognized(unreviewed));
    assert(!LowerToMaxwell(std::array{unreviewed, EXIT}));

    // Bit 60 may only reach lowering for the demonstrated F32.F16 form.
    Instruction wrong_format = high;
    wrong_format.words[2] = 0x00200800U;
    assert(recognized(wrong_format));
    assert(!LowerToMaxwell(std::array{wrong_format, EXIT}));

    // Unrelated bits outside the pinned ISA mask remain forbidden.
    Instruction foreign_field = high;
    foreign_field.words[1] |= 0x00100000U;
    assert(!recognized(foreign_field));
}
"""

with tempfile.TemporaryDirectory(prefix="ns2-f2f-high-") as td:
    path = Path(td)
    (path / "test.cpp").write_text(code)
    cmd = [
        os.environ.get("CXX", "c++"), "-std=c++20", "-O2",
        "-Wall", "-Wextra", "-Werror", "-pedantic",
        "-fsanitize=undefined", "-fno-sanitize-recover=all",
        "-I", str(src), "-I", str(root / "sources/eden/src"),
        str(path / "test.cpp"), str(src / "shader_recompiler/frontend/ampere/probe.cpp"),
        "-o", str(path / "test"),
    ]
    compiled = subprocess.run(cmd, text=True, capture_output=True, timeout=90)
    if compiled.returncode:
        raise RuntimeError("real F2F lowerer/probe compile failed:\n"
                           + compiled.stdout + compiled.stderr)
    run = subprocess.run([str(path / "test")], text=True, capture_output=True, timeout=30)
    if run.returncode:
        raise RuntimeError("real F2F lowerer/probe assertion failed:\n"
                           + run.stdout + run.stderr)
print("NS2_AMPERE_F2F_HIGH_HOST_PASS original_doom=1 low=1 high=1 maxwell_bit41=1 invalid_modes=2 foreign_field=1 ps5=unverified")
