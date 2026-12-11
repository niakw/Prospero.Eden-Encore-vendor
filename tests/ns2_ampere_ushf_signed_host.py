#!/usr/bin/env python3
"""Real Ampere USHF signed-high-word shift with upstream captured NS2 opcode.

Compile the *active* lowerer and ISA probe; prove signed wrap, clamp,
the existing unsigned HI route, and fail-closed malformed instructions.
This does not run a game or the PS5 binary.
"""
from pathlib import Path
import os
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
src=root/"encore-active/eden/src"
code=r"""
#include <array>
#include <cassert>
#include <cstdint>
#include "shader_recompiler/frontend/ampere/lower_to_maxwell.h"
#include "shader_recompiler/frontend/ampere/probe.h"

using Shader::Ampere::Instruction;
using Shader::Ampere::LowerToMaxwell;
using Shader::Ampere::ProbeProgram;
using Shader::Ampere::ProbeStatus;

constexpr Instruction EXIT{{0x0000794dU,0,0x03800000U,0}};
constexpr Instruction WRAP{{0x3f057299U,0x00000005U,0x08011c06U,0x000fe200U}};

bool admitted(const Instruction& insn) {
    std::array<std::uint8_t,16> bytes{};
    for (unsigned w=0;w<4;++w)
        for (unsigned i=0;i<4;++i)
            bytes[w*4+i]=static_cast<std::uint8_t>(insn.words[w]>>(i*8));
    return ProbeProgram(bytes).status==ProbeStatus::Recognized;
}
std::uint64_t find(const auto& lowered, std::uint16_t opcode) {
    for (const auto word:lowered.instructions)
        if (static_cast<std::uint16_t>(word>>48)==opcode) return word;
    return 0;
}
int main() {
    // Metroid Prime 4 NS2, captured USHF.R.S32.W.HI UR5,URZ,UR5,UR6.
    assert(admitted(WRAP));
    const auto w=LowerToMaxwell(std::array{WRAP,EXIT});
    assert(w);
    const auto shr=find(w,0x5c29);
    assert(shr);
    assert((shr & 255U)==216U+5U);
    assert(((shr>>8)&255U)==216U+6U);
    assert(((shr>>20)&255U)==216U+5U);
    assert(((shr>>39)&1U)==1U);
    assert(((shr>>48)&1U)==1U);
    assert(find(w,0x3820)==0);

    // Non-wrap clamps the signed shift to 31 before reading the HI word.
    auto non_wrap=WRAP;
    non_wrap.words[2] &= ~0x800U;
    assert(admitted(non_wrap));
    const auto c=LowerToMaxwell(std::array{non_wrap,EXIT});
    assert(c);
    const auto minmax=find(c,0x3820);
    const auto shifted=find(c,0x5c29);
    assert(minmax && shifted);
    assert((minmax & 255U)==250U);
    assert(((minmax>>8)&255U)==216U+5U);
    assert(((minmax>>20)&255U)==31U);
    assert(((shifted>>20)&255U)==250U);
    assert(((shifted>>48)&1U)==1U);

    // The historical unsigned shift remains a separate working route.
    auto unsigned_hi=WRAP;
    unsigned_hi.words[2]=0x08011e06U;
    assert(admitted(unsigned_hi));
    const auto old=LowerToMaxwell(std::array{unsigned_hi,EXIT});
    assert(old);
    assert(find(old,0x5c28)!=0);

    // A non-zero low word must not be reinterpreted as the signed form.
    auto nonzero=WRAP;
    nonzero.words[0]=(nonzero.words[0]&0x00ffffffU) | (4U<<24);
    assert(admitted(nonzero));
    assert(!LowerToMaxwell(std::array{nonzero,EXIT}));

    // Reject invalid uniform register encodings, field collisions and
    // disallowed predication; do not make unsupported shapes silently draw.
    auto out_of_bank=WRAP;
    out_of_bank.words[1]=0x40U;
    assert(!admitted(out_of_bank));
    assert(!LowerToMaxwell(std::array{out_of_bank,EXIT}));
    // Bit 9 would turn the encoding into the legitimate old U32 right
    // shift (0x08011e06), so perturb bit 8 instead: neither signed nor
    // one of the preserved unsigned encodings may accept this shape.
    auto foreign=WRAP;
    foreign.words[2] |= 0x100U;
    assert(admitted(foreign));
    assert(!LowerToMaxwell(std::array{foreign,EXIT}));
    auto predicated=WRAP;
    predicated.words[0] &= ~(0xfU<<12);
    predicated.words[0] |= 6U<<12;
    assert(admitted(predicated));
    assert(!LowerToMaxwell(std::array{predicated,EXIT}));
}
"""
with tempfile.TemporaryDirectory(prefix="ns2-ushf-signed-") as td:
    dest=Path(td)
    (dest/"test.cpp").write_text(code)
    cmd=[
        os.getenv("CXX","c++"), "-std=c++20","-O2",
        "-Wall","-Wextra","-Werror","-pedantic",
        "-fsanitize=undefined","-fno-sanitize-recover=all",
        "-I",str(src),"-I",str(root/"sources/eden/src"),
        str(dest/"test.cpp"),
        str(src/"shader_recompiler/frontend/ampere/probe.cpp"),
        "-o",str(dest/"test")
    ]
    compiled=subprocess.run(cmd,text=True,capture_output=True,timeout=90)
    if compiled.returncode:
        raise RuntimeError("real Ampere USHF compile failed:\n"
                           +compiled.stdout+compiled.stderr)
    run=subprocess.run([str(dest/"test")],text=True,capture_output=True,timeout=30)
    if run.returncode:
        raise RuntimeError("real Ampere USHF assertions failed:\n"
                           +run.stdout+run.stderr)
print("NS2_AMPERE_USHF_S32_HOST_PASS signed_wrap=1 clamp31=1 "
      "old_unsigned_hi=1 unreviewed_rejected=4 ps5=unverified")
