#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Real Ampere RED lowering -> Maxwell RED, with data-width / spill guards.

Based on the generic 0x98e modes compared with Lichii nx2 and Encore's active
Maxwell GlobalAtomic consumer. Host compile only: no PS5/RADV/gameplay claim.
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
LOWER = ROOT / "encore-active/eden/src/shader_recompiler/frontend/ampere/lower_to_maxwell.h"
PRESSURE = ROOT / "encore-active/eden/src/shader_recompiler/frontend/ampere/register_pressure.h"
MAXWELL = ROOT / "encore-active/eden/src/shader_recompiler/frontend/maxwell/translate/impl/atomic_operations_global_memory.cpp"
lower, pressure, consumer = (p.read_text() for p in (LOWER, PRESSURE, MAXWELL))
assert "const bool wide_data = type == 2 || type == 5;" in lower
assert "type == 4 || type > 5 || (type == 3 && operation != 0)" in lower
assert "operand(32, input.Bits(73, 3) == 2 || input.Bits(73, 3) == 5 ? 2 : 1);" in pressure
assert "case AtomSize::U64:" in consumer and "case AtomSize::S64:" in consumer
assert "case AtomSize::F32:" in consumer and "void TranslatorVisitor::RED(u64 insn)" in consumer

cpp = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
using Shader::Ampere::Instruction;
using Shader::Ampere::LowerToMaxwell;
static Instruction Exit() {
    Instruction insn{};
    insn.words[0] = 0x94dU | (7U << 12);
    insn.words[2] = 7U << 23;
    return insn;
}
static Instruction Red(unsigned type, unsigned op, unsigned data, unsigned addr = 12,
                       unsigned offset24 = 0) {
    // Ampere RED.E.ADD.U32 [R12], R12, ordinary 64-bit GPR pointer.
    Instruction insn{{0x0cff798eU, 0x0000000cU, 0x0010e100U, 0x000fea00U}};
    insn.words[0] = (insn.words[0] & 0x00ffffffU) | (addr << 24);
    insn.words[1] = (offset24 << 8) | data;
    insn.words[2] = (insn.words[2] & ~(7U << 9) & ~(7U << 23)) |
                    (type << 9) | (op << 23);
    return insn;
}
static std::uint64_t RedWord(const auto& lowered) {
    for (const auto word : lowered.instructions)
        if ((word >> 56) == 0xeb)
            return word;
    assert(false);
    return 0;
}
static void Check(unsigned type, unsigned op, unsigned data, unsigned addr = 12,
                  unsigned offset = 0) {
    const auto lowered = LowerToMaxwell(std::array{Red(type,op,data,addr,offset), Exit()});
    if (!lowered) std::cerr << lowered.error << " at " << lowered.error_offset << '\\n';
    assert(lowered);
    const auto word = RedWord(lowered);
    assert(((word >> 20) & 7U) == type);
    assert(((word >> 23) & 7U) == op);
    assert(((word >> 28) & 0xfffffU) == (offset & 0xfffffU));
    assert((word & 255U) == data);
    assert(((word >> 8) & 255U) == addr);
}
static void Reject(unsigned type, unsigned op, unsigned data, unsigned addr = 12,
                   unsigned offset = 0,
                   const char* expected = "native global reduction mode") {
    const auto result = LowerToMaxwell(std::array{Red(type,op,data,addr,offset),Exit()});
    assert(!result);
    if (result.error != expected)
        std::cerr << "Unexpected rejection for RED type=" << type
                  << " op=" << op << " data=" << data
                  << ": " << result.error << '\\n';
    assert(result.error == expected);
}
int main() {
    Check(0,0,12); // U32 ADD
    Check(1,1,14); // S32 MIN
    Check(0,3,255); // U32 AND with RZ is legal
    Check(2,0,12); // U64 ADD, paired data registers
    Check(5,1,16); // S64 MIN, paired data registers
    Check(3,0,20); // F32 ADD
    Check(2,0,248); // final aligned pair before reserved bank
    Check(2,0,12,12,4);
    Check(2,0,12,12,0xfffffc); // signed 20-bit negative four
    Reject(2,0,13); // odd base cannot form a U64 pair
    Reject(2,0,255); // RZ cannot form a U64 pair
    Reject(5,0,250,12,0,"native program uses lowering scratch registers"); // reserved data scratch
    Reject(0,0,250,12,0,"native program uses lowering scratch registers"); // scalar scratch
    Reject(4,0,12); // unsupported type
    Reject(6,0,12); // unsupported type
    Reject(3,1,12); // F32 only allows ADD
    Reject(2,0,12,12,0x80000); // beyond signed 20-bit
    // Explicit spills preserve a whole 64-bit pair, not just its base.
    const auto original = std::array{Red(2,0,248),Exit()};
    const auto spilled = LowerToMaxwell(original, {}, true);
    if (!spilled) std::cerr << spilled.error << '\\n';
    assert(spilled);
    const auto word = RedWord(spilled);
    const auto physical_data = static_cast<unsigned>(word & 255U);
    assert(physical_data < 248U && !(physical_data & 1U));
}
""".replace("'\\\\n'","'\\n'")
with tempfile.TemporaryDirectory(prefix="encore-ampere-red-") as d:
    src = Path(d) / "red.cpp"
    src.write_text(cpp)
    for opt in ("-O0", "-O2"):
        exe = Path(d) / ("red" + opt)
        compiler = os.environ.get("CXX", "c++")
        built = subprocess.run(
            [compiler, "-std=c++20", opt, "-Wall", "-Wextra", "-Werror",
             "-fsanitize=undefined", "-fno-sanitize-recover=all",
             "-I", str(ROOT / "encore-active/eden/src"),
             "-I", str(ROOT / "sources/eden/src"),
             str(src), "-o", str(exe)], text=True, capture_output=True, timeout=100)
        assert built.returncode == 0, (opt,built.stderr[-3500:])
        executed = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
        assert executed.returncode == 0, (opt,executed.stderr[-3500:])
        print("NS2_AMPERE_RED_REAL_CPP_PASS", opt,
              "u32=1 s32=1 u64=1 s64=1 f32=1 rz=1 spill_pair=1 "
              "invalid_modes=reject console=unverified")
