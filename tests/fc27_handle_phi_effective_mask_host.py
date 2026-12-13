#!/usr/bin/env python3
"""Compile selected FC27 bindless Phi identity with differential guest-word oracles.

The C++ under test is extracted verbatim from the selected production
texture_pass.cpp and shader_info.h. No PS5 pixel-readback claim is made.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = root / "encore-active/eden/src"
texture = (src / "shader_recompiler/ir_opt/texture_pass.cpp").read_text()
shader = (src / "shader_recompiler/shader_info.h").read_text()
def extract(source, start, end):
    assert source.count(start) == 1, (start, source.count(start))
    begin = source.index(start)
    assert source[begin:].count(end) == 1, end
    return source[begin:source.index(end, begin)]
transform = extract(shader, "constexpr u32 TEXTURE_HANDLE_RIGHT_SHIFT =",
                    "\n// A logical shift can discard bits")
dynamic = extract(texture, "bool SameHandleDynamicOffset(",
                  "\nbool SameHandlePrimarySource(")
owner = extract(texture, "bool SameEffectiveHandleTerm(",
                "\n// Remove the variable contribution")
assert "bool SameHandleExpression(" in owner
assert "TransformTextureHandleWord(~0U, mask_a, shift_a)" in owner
assert "lhs == 0 || shift_a == shift_b" in owner
assert "SameHandleDynamicOffset(a.dynamic_offset, b.dynamic_offset)" in owner
assert "a.count != b.count" in owner
assert "a.secondary_is_dynamic == b.secondary_is_dynamic" in owner
assert "TEXTURE_HANDLE_RIGHT_SHIFT" in transform

prefix = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <utility>
using u32=std::uint32_t;
using u64=std::uint64_t;
namespace IR {
struct U32 {
    u32 identity{};
    bool IsEmpty() const noexcept { return identity == 0; }
    U32 Resolve() const noexcept { return *this; }
    bool operator==(const U32&) const = default;
};
}
struct ConstBufferAddr {
    u32 index{},offset{},shift_left{},primary_mask{~0U},literal_bits{};
    u32 secondary_index{},secondary_offset{},secondary_shift_left{},secondary_mask{~0U};
    IR::U32 dynamic_offset{};
    u32 count{1};
    bool has_secondary{},secondary_is_dynamic{};
};
// The equal-SSA case is exercised here. The selected engine already has a
// separate proof for equivalent scaled SSA indices; this test deliberately
// never guesses two unrelated dynamic indices equal.
bool SameDynamicTextureIndex(const IR::U32&,const IR::U32&) { return false; }
'''
tail = r'''
[[noreturn]] void Fail(const char* label) {
    std::fprintf(stderr, "%s\n", label);
    std::exit(17);
}
void Check(bool ok, const char* label) { if (!ok) Fail(label); }
u32 Eval(const ConstBufferAddr& h, u32 primary, u32 secondary) {
    return TransformTextureHandleWord(primary,h.primary_mask,h.shift_left) |
        (h.has_secondary ? TransformTextureHandleWord(
            secondary,h.secondary_mask,h.secondary_shift_left) : 0U) |
        h.literal_bits;
}
bool CheckAllWords(const ConstBufferAddr& lhs,const ConstBufferAddr& rhs) {
    if(Eval(lhs,0,0)!=Eval(rhs,0,0)) return false;
    for(u32 i=0;i<32;++i) {
        const u32 word = u32{1}<<i;
        if(Eval(lhs,word,0)!=Eval(rhs,word,0) ||
           Eval(lhs,0,word)!=Eval(rhs,0,word)) return false;
    }
    std::mt19937 rng{0xFC27u};
    for(u32 i=0;i<128;++i) {
        const u32 a=rng(),b=rng();
        if(Eval(lhs,a,b)!=Eval(rhs,a,b)) return false;
    }
    return true;
}
int main() {
    ConstBufferAddr a{};
    a.index=5;a.offset=32;a.primary_mask=~0U;
    ConstBufferAddr b=a;
    b.primary_mask=0x7fffffffU;
    a.shift_left=b.shift_left=1;
    Check(SameHandleExpression(a,b), "FC27_PHI_LOST_EQUIVALENCE_LEFT_TRUNCATED");
    Check(CheckAllWords(a,b), "FC27_PHI_INVALID_EQUIVALENCE_LEFT_TRUNCATED");
    a.shift_left=b.shift_left=TEXTURE_HANDLE_RIGHT_SHIFT|1;
    a.primary_mask=~0U;b.primary_mask=~1U;
    Check(SameHandleExpression(a,b), "FC27_PHI_LOST_EQUIVALENCE_RIGHT_TRUNCATED");
    Check(CheckAllWords(a,b), "FC27_PHI_INVALID_EQUIVALENCE_RIGHT_TRUNCATED");
    a.shift_left=b.shift_left=0;
    a.primary_mask=~0U;b.primary_mask=0x7fffffffU;
    a.literal_bits=b.literal_bits=0x80000000U;
    Check(SameHandleExpression(a,b), "FC27_PHI_LOST_EQUIVALENCE_LITERAL_MASK");
    Check(CheckAllWords(a,b), "FC27_PHI_INVALID_EQUIVALENCE_LITERAL_MASK");
    a.literal_bits=b.literal_bits=0;
    a.primary_mask=b.primary_mask=0;
    a.shift_left=7;b.shift_left=TEXTURE_HANDLE_RIGHT_SHIFT|13;
    Check(SameHandleExpression(a,b), "FC27_PHI_LOST_EQUIVALENCE_ZERO_TERM");
    Check(CheckAllWords(a,b), "FC27_PHI_INVALID_EQUIVALENCE_ZERO_TERM");

    a=ConstBufferAddr{};a.index=5;a.offset=32;a.primary_mask=1;a.shift_left=1;
    b=a;b.primary_mask=2;b.shift_left=0;
    Check(!SameHandleExpression(a,b), "FC27_PHI_SOURCE_BIT_MISMATCH");
    Check(!CheckAllWords(a,b), "FC27_PHI_ORACLE_FAILED_SOURCE_BIT_MISMATCH");
    a=ConstBufferAddr{};a.index=5;a.offset=32;
    b=a;b.index=6;
    Check(!SameHandleExpression(a,b), "FC27_PHI_DIFFERENT_CBUF_BANK");
    b=a;b.offset=36;
    Check(!SameHandleExpression(a,b), "FC27_PHI_DIFFERENT_CBUF_WORD");
    b=a;b.dynamic_offset={1};
    Check(!SameHandleExpression(a,b), "FC27_PHI_DIFFERENT_DYNAMIC_INDEX");
    a.dynamic_offset={2};
    Check(!SameHandleExpression(a,b), "FC27_PHI_DIFFERENT_DYNAMIC_INDEX2");
    b=a;b.count=8;
    Check(!SameHandleExpression(a,b), "FC27_PHI_DIFFERENT_DESCRIPTOR_EXTENT");
    b=a;b.literal_bits=1;
    Check(!SameHandleExpression(a,b), "FC27_PHI_DIFFERENT_FORCED_BIT");
    a=ConstBufferAddr{};a.index=5;a.offset=32;
    a.has_secondary=true;a.secondary_index=7;a.secondary_offset=48;
    a.secondary_mask=~0U;a.secondary_shift_left=1;
    b=a;b.secondary_mask=0x7fffffffU;
    Check(SameHandleExpression(a,b), "FC27_PHI_LOST_EQUIVALENCE_SECONDARY");
    Check(CheckAllWords(a,b), "FC27_PHI_INVALID_EQUIVALENCE_SECONDARY");
    b=a;b.secondary_index=6;
    Check(!SameHandleExpression(a,b), "FC27_PHI_DIFFERENT_SECONDARY_BANK");
    b=a;b.secondary_is_dynamic=true;
    Check(!SameHandleExpression(a,b), "FC27_PHI_DIFFERENT_SECONDARY_STRIDE");
    b=a;b.has_secondary=false;
    Check(!SameHandleExpression(a,b), "FC27_PHI_MISSING_SECONDARY");

    // Differential property: whenever the production helper accepts a pair
    // of identical-source terms, exhaustive one-hot probes plus fixed random
    // words must agree. For mask/OR/shift algebra this distinguishes all
    // 32 input-bit dependencies and catches source-bit swapping.
    std::mt19937 rng{0x2731A1u};
    const u32 shifts[]{0,1,7,23,31,TEXTURE_HANDLE_RIGHT_SHIFT|1,
                       TEXTURE_HANDLE_RIGHT_SHIFT|7,
                       TEXTURE_HANDLE_RIGHT_SHIFT|31};
    unsigned accepted=0;
    for(unsigned i=0;i<4096;++i) {
        a=ConstBufferAddr{};a.index=5;a.offset=32;
        a.primary_mask=rng();a.literal_bits=rng()&rng();
        a.shift_left=shifts[rng()%8];
        b=a;b.primary_mask=rng();b.shift_left=shifts[rng()%8];
        if(SameHandleExpression(a,b)) {
            ++accepted;
            Check(CheckAllWords(a,b), "FC27_PHI_DIFFERENTIAL_FALSE_MERGE");
        }
    }
    std::printf("FC27_PHI_EFFECTIVE_MASK_SELECTED_CPP_PASS accepted=%u\n",accepted);
}
'''
def compile_run(tmp, name, body, compiler, expect_pass, marker=None):
    source = tmp/(name+".cpp")
    exe = tmp/(name+".exe")
    source.write_text(prefix+"\n"+transform+"\n"+dynamic+"\n"+body+"\n"+tail)
    subprocess.run([compiler,"-std=c++20","-O1","-g0","-Wall","-Wextra","-Werror",
                    "-fsanitize=undefined","-fno-sanitize-recover=all",
                    str(source),"-o",str(exe)],check=True,timeout=90)
    result = subprocess.run([str(exe)],capture_output=True,text=True,timeout=60)
    if expect_pass:
        if result.returncode or "FC27_PHI_EFFECTIVE_MASK_SELECTED_CPP_PASS" not in result.stdout:
            raise RuntimeError(f"{name} exited {result.returncode}:\n{result.stderr[-3000:]}")
        print(compiler,result.stdout.strip())
    elif result.returncode != 17 or marker not in result.stderr:
        raise RuntimeError(f"negative mutant {name} not detected: "
                           f"{result.returncode}\n{result.stderr[-3000:]}")

with tempfile.TemporaryDirectory(prefix="fc27-phi-effective-") as work:
    tmp = Path(work)
    for cc in ("g++","clang++"):
        if not shutil.which(cc):
            raise RuntimeError(f"missing compiler: {cc}")
        compile_run(tmp,"selected-"+cc.replace("+","p"),owner,cc,True)
    # The old strict equality must FAIL the first proved equivalent case.
    legacy = """bool SameEffectiveHandleTerm(u32 mask_a, u32 shift_a,
                                 u32 mask_b, u32 shift_b, u32) {
    return mask_a==mask_b && shift_a==shift_b;
}"""
    assert owner.count("bool SameEffectiveHandleTerm(") == 1
    end = owner.index("\nbool SameHandleExpression(")
    old_owner = legacy + "\n" + owner[end+1:]
    compile_run(tmp,"negative-strict-mask",old_owner,"g++",False,
                "FC27_PHI_LOST_EQUIVALENCE_LEFT_TRUNCATED")
    # Removing shift identity silently conflates two DIFFERENT source bits.
    bad = owner.replace("(lhs == 0 || shift_a == shift_b)", "true")
    assert bad != owner
    compile_run(tmp,"negative-ignore-source-shift",bad,"g++",False,
                "FC27_PHI_SOURCE_BIT_MISMATCH")
    print("FC27_PHI_EFFECTIVE_MASK_SELECTED_CPP_PASS gcc=1 clang=1 "
          "strict_mutant=1 unsafe_mutant=1")
