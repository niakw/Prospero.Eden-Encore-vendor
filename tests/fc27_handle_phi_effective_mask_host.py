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
shift_transform = extract(shader, "constexpr void AppendTextureHandleShift(",
                          "\nconstexpr void AppendTextureHandleMask(")
dynamic = extract(texture, "bool SameHandleDynamicOffset(",
                  "\nbool SameHandlePrimarySource(")
owner = extract(texture, "bool SameEffectiveHandleTerm(",
                "\n// Remove the variable contribution")
literal_owner = extract(texture, "ConstBufferAddr LiteralHandle(u32 raw) {",
                        "\nstd::optional<ConstBufferAddr> Track(")
combiner_owner = extract(texture, "ConstBufferAddr PruneDeadHandlePair(",
                         "\nConstBufferAddr MaskExactHandle(")
variable_owner = extract(texture, "u32 VariableHandleBits(",
                         "\n// Exact reflected-handle ranges")
shift_owner = extract(texture, "ConstBufferAddr ShiftExactHandle(",
                      "\n// Decompose an OR-pair")
shift_start = texture.rfind("    case IR::Opcode::ShiftLeftLogical32:")
assert shift_start >= 0
shift_end = texture.index("\n    case IR::Opcode::BitwiseAnd32:", shift_start)
shift_case = texture[shift_start:shift_end]
assert "return ShiftExactHandle(*lhs, shift.U32(), right);" in shift_case
and_start = texture.index("    case IR::Opcode::BitwiseAnd32: {")
and_end = texture.index("    case IR::Opcode::CompositeExtractU32x2: {", and_start)
and_case = texture[and_start:and_end]
mask_finish = """        if (lhs->has_secondary && (VariableHandleBits(*lhs) & ~lhs->literal_bits) != 0) {
            return PruneDeadHandlePair(*lhs);
        }
"""
assert and_case.count(mask_finish) == 1, "production AND must prune only live CBUF pairs"
assert "std::tie(lhs->shift_left, lhs->index, lhs->offset, lhs->primary_mask)" in combiner_owner
assert "bool SameHandleExpression(" in owner
assert "TransformTextureHandleWord(~0U, mask_a, shift_a)" in owner
assert "lhs == 0 || shift_a == shift_b" in owner
assert "SameHandleDynamicOffset(a.dynamic_offset, b.dynamic_offset)" in owner
assert "a.count != b.count" in owner
assert "a.secondary_is_dynamic == b.secondary_is_dynamic" in owner
assert "TEXTURE_HANDLE_RIGHT_SHIFT" in transform
assert "if (SameHandleExpression(lhs, rhs)) return CanonicalizeConstantHandle(lhs);" in texture
assert "if (SameHandleExpression(*lhs, *rhs)) return CanonicalizeConstantHandle(*lhs);" in texture
assert "if (choose) return CanonicalizeConstantHandle(*choose ? *lhs : *rhs);" in texture

prefix = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <utility>
#include <algorithm>
#include <optional>
#include <stdexcept>
#include <tuple>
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
    u32 index{},offset{},shift_left{};
    u32 secondary_index{},secondary_offset{},secondary_shift_left{};
    IR::U32 dynamic_offset{};
    u32 count{1};
    bool has_secondary{},secondary_is_dynamic{};
    u32 primary_mask{~0U},secondary_mask{~0U},literal_bits{};
};
constexpr u32 IMMEDIATE_HANDLE_CBUF_INDEX=~u32{0};
struct NotImplementedException : std::runtime_error {
    using std::runtime_error::runtime_error;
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
    if (h.index == IMMEDIATE_HANDLE_CBUF_INDEX) return h.offset;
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
    // Even unrelated CBUF banks/strides collapse to the SAME guest value
    // when the entire selected handle is provably constant. This used to
    // throw "Distinct bindless handle phi arms" despite identical pixels.
    ConstBufferAddr dead{};
    dead.index=5; dead.offset=32; dead.primary_mask=0;
    dead.literal_bits=0x12345678U;
    auto dead_other=dead;
    dead_other.index=7; dead_other.offset=128;
    dead_other.dynamic_offset={55}; dead_other.count=64;
    Check(SameHandleExpression(dead,dead_other), "FC27_PHI_DEAD_CBUF_ARMS");
    Check(CheckAllWords(dead,dead_other), "FC27_PHI_DEAD_CBUF_ORACLE");
    auto dead_literal=LiteralHandle(0x12345678U);
    const auto canonical=CanonicalizeConstantHandle(dead);
    Check(canonical.index==IMMEDIATE_HANDLE_CBUF_INDEX &&
          canonical.offset==0x12345678U &&
          CheckAllWords(canonical,dead),
          "FC27_MINMAX_DEAD_CBUF_SOURCE");
    Check(SameHandleExpression(dead,dead_literal), "FC27_PHI_DEAD_TO_LITERAL");
    Check(CheckAllWords(dead,dead_literal), "FC27_PHI_DEAD_TO_LITERAL_ORACLE");
    Check(ConstantTextureHandleValue(dead) == 0x12345678U &&
          ConstantTextureHandleValue(dead_other) == 0x12345678U,
          "FC27_PHI_CONSTANT_CANONICALIZATION");
    dead.primary_mask=0x80000000U;
    dead.literal_bits|=0x80000000U; // source bit is forced to one.
    const auto forced_literal=LiteralHandle(0x92345678U);
    Check(SameHandleExpression(dead,forced_literal),
          "FC27_PHI_FORCED_SOURCE_CONSTANT");
    Check(CheckAllWords(dead,forced_literal),
          "FC27_PHI_FORCED_SOURCE_CONSTANT_ORACLE");
    dead.primary_mask=1; dead.literal_bits=0x12345678U;
    Check(!SameHandleExpression(dead,dead_literal),
          "FC27_PHI_LIVE_CBUF_MUST_NOT_ALIAS_LITERAL");
    const auto live_normalized=CanonicalizeConstantHandle(dead);
    Check(live_normalized.index==dead.index && live_normalized.offset==dead.offset &&
          CheckAllWords(live_normalized,dead),
          "FC27_MINMAX_LIVE_CBUF_UNCHANGED");
    Check(!CheckAllWords(dead,dead_literal),
          "FC27_PHI_LIVE_CBUF_ORACLE");
    dead.primary_mask=0; dead.literal_bits=0x12345679U;
    Check(!SameHandleExpression(dead,dead_literal),
          "FC27_PHI_DIFFERENT_LITERAL_REMAINS_DISTINCT");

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
    // Production CombineHandleOr previously used three unrelated '>' checks
    // (including unconditional swap for any shifted lhs). For fixed CBUF
    // words this could give opposite descriptors for A|B and B|A, making
    // equivalent Phi arms fail. Verify both source order AND guest bits.
    const auto prove_or_commutes = [&](u32 shift_a, u32 shift_b,
                                       u32 bank_a, u32 offset_a,
                                       u32 bank_b, u32 offset_b) {
        ConstBufferAddr ca{},cb{};
        ca.index=bank_a;ca.offset=offset_a;ca.shift_left=shift_a;
        ca.primary_mask=0x00ff00ffU;
        cb.index=bank_b;cb.offset=offset_b;cb.shift_left=shift_b;
        cb.primary_mask=0xff00ff00U;
        const auto forward=CombineHandleOr(ca,cb);
        const auto reverse=CombineHandleOr(cb,ca);
        Check(forward && reverse && forward->has_secondary && reverse->has_secondary,
              "FC27_OR_MISSING_TWO_WORD_DESCRIPTOR");
        Check(SameHandleExpression(*forward,*reverse),
              "FC27_OR_NONCOMMUTATIVE_FIXED_HANDLE");
        const auto evaluate = [&](const ConstBufferAddr& expr, u32 wa, u32 wb) {
            const auto select = [&](u32 bank,u32 offset) {
                if (bank==ca.index && offset==ca.offset) return wa;
                if (bank==cb.index && offset==cb.offset) return wb;
                Fail("FC27_OR_WRONG_CBUF_SOURCE");
            };
            return TransformTextureHandleWord(select(expr.index,expr.offset),
                                               expr.primary_mask,expr.shift_left) |
                   TransformTextureHandleWord(select(expr.secondary_index,expr.secondary_offset),
                                               expr.secondary_mask,expr.secondary_shift_left) |
                   expr.literal_bits;
        };
        for(u32 i=0;i<32;++i) {
            const u32 wa=u32{1}<<i, wb=u32{1}<<((i+11U)%32U);
            const u32 expected=TransformTextureHandleWord(wa,ca.primary_mask,ca.shift_left) |
                               TransformTextureHandleWord(wb,cb.primary_mask,cb.shift_left);
            Check(evaluate(*forward,wa,wb)==expected &&
                  evaluate(*reverse,wa,wb)==expected,
                  "FC27_OR_GUEST_BITS_CHANGED");
        }
        auto different=*reverse;
        different.secondary_index=9;
        Check(!SameHandleExpression(*forward,different),
              "FC27_OR_FALSE_CBUF_ALIAS");
    };
    prove_or_commutes(1,1,5,32,7,48); // Both terms shifted: old comparator swaps twice.
    prove_or_commutes(0,0,5,64,7,32); // Bank and offset compare in opposite directions.
    prove_or_commutes(5,1,5,32,7,48); // Different shifts: preserve earlier unshifted-first policy.

    // A masked-out dynamic CBUF is already a literal, even if the IR still
    // names its previous bank/array. Keeping that dead source when combining
    // OR must not shrink a live table or reject two independent indices.
    ConstBufferAddr dead_source{};
    dead_source.index=5; dead_source.offset=32;
    dead_source.primary_mask=0; dead_source.literal_bits=0x40U;
    dead_source.dynamic_offset={11}; dead_source.count=1;
    ConstBufferAddr live_source{};
    live_source.index=7; live_source.offset=48;
    live_source.primary_mask=0xffU;
    live_source.dynamic_offset={22}; live_source.count=32;
    auto exact_live=live_source; exact_live.literal_bits=0x40U;
    std::optional<ConstBufferAddr> folded;
    try {
        folded=CombineHandleOr(dead_source,live_source);
    } catch (const NotImplementedException&) {
        Fail("FC27_OR_DEAD_DYNAMIC_SOURCE_MUST_NOT_REJECT");
    }
    const auto folded_reverse=CombineHandleOr(live_source,dead_source);
    Check(folded && folded_reverse &&
          !folded->has_secondary && folded->index==7 &&
          folded->dynamic_offset.identity==22 && folded->count==32 &&
          SameHandleExpression(*folded,exact_live) &&
          SameHandleExpression(*folded,*folded_reverse) &&
          CheckAllWords(*folded,exact_live),
          "FC27_OR_DEAD_DYNAMIC_SOURCE_MUST_NOT_REJECT");
    // A live independent word is NOT a neutral term. The strict refusal
    // must survive; otherwise the renderer would silently lose a CBUF.
    dead_source.primary_mask=1;
    bool independent_rejected=false;
    try {
        (void)CombineHandleOr(dead_source,live_source);
    } catch (const NotImplementedException&) {
        independent_rejected=true;
    }
    Check(independent_rejected, "FC27_OR_LIVE_INDEPENDENT_WORD_MUST_REJECT");

    // AND32 can kill one word of a two-word descriptor without killing its
    // other CBUF read. The live return-path must canonicalize the dead word,
    // or the other Phi arm's direct read is incorrectly reported distinct.
    ConstBufferAddr pair{};
    pair.index=5; pair.offset=32; pair.primary_mask=0x00ffffffU;
    pair.has_secondary=true; pair.secondary_index=7; pair.secondary_offset=48;
    pair.secondary_mask=0;
    ConstBufferAddr direct=pair; direct.has_secondary=false;
    direct.secondary_index=0; direct.secondary_offset=0;
    const auto masked_pair=PruneMaskedAndPair(pair);
    Check(masked_pair && !masked_pair->has_secondary &&
          SameHandleExpression(*masked_pair,direct) &&
          CheckAllWords(*masked_pair,direct),
          "FC27_AND_DEAD_CBUF_PHI_REJECT");
    Check(!SameHandleExpression(pair,direct),
          "FC27_AND_EXPECTED_OLD_DISTINCT_PAIR");
    pair.primary_mask=0; pair.secondary_mask=0;
    const auto zero_pair=PruneMaskedAndPair(pair);
    Check(zero_pair && zero_pair->has_secondary &&
          zero_pair->index==pair.index &&
          zero_pair->secondary_index==pair.secondary_index,
          "FC27_AND_ZERO_MASK_LOST_CBUF_PROVENANCE");
    pair.primary_mask=0x00ffffffU; pair.secondary_mask=0xffU;
    const auto live_pair=PruneMaskedAndPair(pair);
    Check(live_pair && live_pair->has_secondary,
          "FC27_AND_DISCARDED_LIVE_CBUF_TERM");
    // The guest computation (A & 0x7fffffff | B & 0x80000000) << 1
    // equals A << 1 for every word. The high bit of B is shifted away.
    // The former direct shift retained B as a live descriptor source and
    // incorrectly rejected an equivalent Phi arm.
    ConstBufferAddr shift_pair{};
    shift_pair.index=5; shift_pair.offset=32;
    shift_pair.primary_mask=0x7fffffffU;
    shift_pair.has_secondary=true;
    shift_pair.secondary_index=7; shift_pair.secondary_offset=48;
    shift_pair.secondary_mask=0x80000000U;
    auto shift_single=shift_pair;
    shift_single.has_secondary=false;
    shift_single.secondary_index=0;shift_single.secondary_offset=0;
    shift_single.primary_mask=~0U;
    shift_single.shift_left=1;
    const auto shifted=ShiftExactHandle(shift_pair,1,false);
    Check(!shifted.has_secondary &&
          SameHandleExpression(shifted,shift_single) &&
          CheckAllWords(shifted,shift_single),
          "FC27_SHIFT_DEAD_PAIR_PHI_REJECT");
    // Witness the precise former mismatch (without altering the oracle).
    auto unpruned=shift_pair;
    AppendTextureHandleShift(unpruned.primary_mask,unpruned.shift_left,1,false);
    AppendTextureHandleShift(unpruned.secondary_mask,unpruned.secondary_shift_left,1,false);
    Check(!SameHandleExpression(unpruned,shift_single) &&
          CheckAllWords(unpruned,shift_single),
          "FC27_SHIFT_OLD_UNPRUNED_PHI_DISTINCT");
    std::printf("FC27_PHI_EFFECTIVE_MASK_SELECTED_CPP_PASS accepted=%u\n",accepted);
}
'''
def compile_run(tmp, name, body, compiler, expect_pass, marker=None, mix_override=None, mask_override=None, shift_override=None):
    source = tmp/(name+".cpp")
    exe = tmp/(name+".exe")
    mask_body = mask_finish if mask_override is None else mask_override
    mask_prune = """
std::optional<ConstBufferAddr> PruneMaskedAndPair(std::optional<ConstBufferAddr> lhs) {
""" + mask_body + """    return lhs;
}
"""
    source.write_text(prefix+"\n"+transform+"\n"+shift_transform+"\n"+dynamic+"\n"+literal_owner+"\n"+
                      body+"\n"+variable_owner+"\n"+
                      (mix_override if mix_override is not None else combiner_owner)+"\n"+
                      (shift_override if shift_override is not None else shift_owner)+"\n"+
                      mask_prune+"\n"+tail)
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
    # Retain the independent constant-handle helper when mutating only
    # SameEffectiveHandleTerm; otherwise the mutant fails to compile before
    # the actual semantic assertion is reached.
    end = owner.index("\nstd::optional<u32> ConstantTextureHandleValue(")
    old_owner = legacy + "\n" + owner[end+1:]
    compile_run(tmp,"negative-strict-mask",old_owner,"g++",False,
                "FC27_PHI_LOST_EQUIVALENCE_LEFT_TRUNCATED")
    # The former strict CBUF provenance rule rejects provably equal
    # dead-source constants. Keep a negative mutant for the live owner.
    constant_arm = """    const auto lhs_constant = ConstantTextureHandleValue(a);
    const auto rhs_constant = ConstantTextureHandleValue(b);
    if (lhs_constant || rhs_constant)
        return lhs_constant && rhs_constant && *lhs_constant == *rhs_constant;
"""
    assert owner.count(constant_arm) == 1
    old_source_owner=owner.replace(constant_arm, "")
    compile_run(tmp,"negative-dead-source-phi",old_source_owner,"g++",False,
                "FC27_PHI_DEAD_CBUF_ARMS")
    # Reproduce the old min/max canonicalization bug: an equivalent
    # zero-variable CBUF remained a live descriptor instead of a literal.
    canonical_body = """    if (const auto raw = ConstantTextureHandleValue(addr))
        return LiteralHandle(*raw);
    return addr;"""
    assert owner.count(canonical_body) == 1
    old_minmax = owner.replace(canonical_body, "    return addr;")
    compile_run(tmp,"negative-dead-minmax-cbuf",old_minmax,"g++",False,
                "FC27_MINMAX_DEAD_CBUF_SOURCE")
    # Removing shift identity silently conflates two DIFFERENT source bits.
    bad = owner.replace("(lhs == 0 || shift_a == shift_b)", "true")
    assert bad != owner
    compile_run(tmp,"negative-ignore-source-shift",bad,"g++",False,
                "FC27_PHI_SOURCE_BIT_MISMATCH")
    # The predecessor preserved all-masked single-word CBUFs in OR pairs.
    # This can reject an otherwise valid live table or inherit the dead
    # table's narrower dynamic bound. Fail only at the new causal witness.
    new_dead = """    lhs = CanonicalizeConstantHandle(PruneDeadHandlePair(*lhs));
    rhs = CanonicalizeConstantHandle(PruneDeadHandlePair(*rhs));"""
    old_dead = """    lhs = PruneDeadHandlePair(*lhs);
    rhs = PruneDeadHandlePair(*rhs);"""
    assert combiner_owner.count(new_dead) == 1
    old_dead_combiner = combiner_owner.replace(new_dead, old_dead, 1)
    compile_run(tmp,"negative-dead-or-cbuf",owner,"g++",False,
                "FC27_OR_DEAD_DYNAMIC_SOURCE_MUST_NOT_REJECT",old_dead_combiner)
    legacy_sort = """        (!both_dynamic && !lhs_dynamic && !rhs_dynamic &&
         (lhs->shift_left > 0 || lhs->index > rhs->index || lhs->offset > rhs->offset))"""
    fixed_sort = """        // Fixed CBUF words must also have a *total* order. The old
        // (lhs shift != 0 || lhs bank > rhs bank || lhs offset > rhs offset)
        // rule could swap BOTH A|B and B|A, leaving opposite Phi arms
        // with different descriptor identities despite identical guest bits.
        (!lhs_dynamic && !rhs_dynamic &&
         std::tie(lhs->shift_left, lhs->index, lhs->offset, lhs->primary_mask) >
         std::tie(rhs->shift_left, rhs->index, rhs->offset, rhs->primary_mask))"""
    assert combiner_owner.count(fixed_sort)==1
    old_combiner=combiner_owner.replace(fixed_sort,legacy_sort)
    compile_run(tmp,"negative-legacy-fixed-or",owner,"g++",False,
                "FC27_OR_NONCOMMUTATIVE_FIXED_HANDLE",old_combiner)
    old_mask_finish = mask_finish.replace(
        "return PruneDeadHandlePair(*lhs);", "return lhs;")
    assert old_mask_finish != mask_finish
    compile_run(tmp,"negative-dead-and-pair",owner,"g++",False,
                "FC27_AND_DEAD_CBUF_PHI_REJECT",mask_override=old_mask_finish)
    assert shift_owner.count("return PruneDeadHandlePair(addr);") == 1
    old_shift_owner = shift_owner.replace("return PruneDeadHandlePair(addr);",
                                          "return addr;", 1)
    compile_run(tmp,"negative-unpruned-handle-shift",owner,"g++",False,
                "FC27_SHIFT_DEAD_PAIR_PHI_REJECT",shift_override=old_shift_owner)
    print("FC27_PHI_EFFECTIVE_MASK_SELECTED_CPP_PASS gcc=1 clang=1 "
          "strict_mutant=1 unsafe_mutant=1 legacy_fixed_or_mutant=1 "
          "dead_pair_mutant=1 dead_source_phi_mutant=1 dead_minmax_mutant=1 "
          "shift_dead_pair_mutant=1")


# Compile the selected AND32 case verbatim: its symbolic proof previously
# threw before the existing bank-1 zero-mask/cyclic fallback could run.
# This is a bounded host witness, not a replay of FC27 guest shader bytes.
and_start = texture.index("    case IR::Opcode::BitwiseAnd32: {",
                          texture.index("std::optional<ConstBufferAddr> TryGetConstBuffer(",
                                        texture.index("bool IsSeedPreservingSelectPhiBackedge(")))
and_stop = texture.index("    case IR::Opcode::CompositeExtractU32x2: {", and_start)
selected_and = texture[and_start:and_stop]
new_and = """            // Exact symbolic intersection takes priority. If its traversal
            // rejects a cyclic operand, the existing bank-1 constant-mask
            // fallback may still prove the AND result. Preserve the refusal
            // without a bank-1 mask; nonzero masks still track the live side.
            std::optional<ConstBufferAddr> lhs, rhs;
            try {
                lhs = TrackCached(op1, env, host_info, block);
                rhs = TrackCached(op2, env, host_info, block);
            } catch (const NotImplementedException&) {
                if (!TryGetConstant(op1, env) && !TryGetConstant(op2, env))
                    throw;
            }
            if (lhs && rhs) {
                if (auto exact = IntersectHandleExpressions(*lhs, *rhs)) return exact;
            }"""
old_and = """            const auto lhs = TrackCached(op1, env, host_info, block);
            const auto rhs = TrackCached(op2, env, host_info, block);
            if (lhs && rhs) {
                if (auto exact = IntersectHandleExpressions(*lhs, *rhs)) return exact;
            }"""
assert selected_and.count(new_and) == 1
old_and_mutant = selected_and.replace(new_and, old_and)
and_fixture = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string_view>
using u32=std::uint32_t;
namespace IR {
enum class Opcode { BitwiseAnd32, GetCbufU32, Cycle, Unsupported };
struct Inst;
struct Value {
    const Inst* node{}; u32 val{}; bool immediate{};
    Value() = default;
    Value(u32 x) : node(nullptr), val(x), immediate(true) {}
    static Value From(const Inst& i) {Value v;v.node=&i;return v;}
    static Value Imm(u32 x) {return Value{x};}
    Value Resolve() const {return *this;}
    bool IsImmediate() const {return immediate;}
    u32 U32() const {assert(immediate);return val;}
};
struct Inst {
    Opcode code{}; std::array<Value,2> args{};
    Opcode GetOpcode() const {return code;}
    Value Arg(unsigned i) const {return args.at(i);}
};
struct Block {};
}
struct Environment { u32 bank1{}; };
struct HostTranslateInfo {};
struct NotImplementedException : std::runtime_error {using std::runtime_error::runtime_error;};
struct ConstBufferAddr {
    u32 index{},offset{},shift_left{},primary_mask{~u32{0}};
    u32 secondary_mask{~u32{0}},secondary_shift_left{},literal_bits{};
    bool has_secondary{};
};
constexpr u32 IMMEDIATE_HANDLE_CBUF_INDEX=~u32{0};
ConstBufferAddr LiteralHandle(u32 word) {
    ConstBufferAddr h{};h.index=IMMEDIATE_HANDLE_CBUF_INDEX;h.offset=word;return h;
}
IR::Value ResolveTextureHandleValue(IR::Value v,const IR::Block*) {return v;}
std::optional<u32> TryGetConstant(IR::Value& v,Environment& env) {
    if(!v.node || v.node->GetOpcode()!=IR::Opcode::GetCbufU32) return std::nullopt;
    const auto index=v.node->Arg(0), offset=v.node->Arg(1);
    if(!index.IsImmediate() || !offset.IsImmediate() || index.U32()!=1)return std::nullopt;
    return env.bank1;
}
std::optional<ConstBufferAddr> TrackCached(IR::Value v,Environment&,
                                           const HostTranslateInfo&,const IR::Block*) {
    if(v.IsImmediate())return LiteralHandle(v.U32());
    if(!v.node)return std::nullopt;
    if(v.node->GetOpcode()==IR::Opcode::Cycle)
        throw NotImplementedException("Cyclic bindless handle expression is not implemented");
    if(v.node->GetOpcode()==IR::Opcode::Unsupported)
        throw NotImplementedException("Unsupported bindless handle is not implemented");
    if(v.node->GetOpcode()!=IR::Opcode::GetCbufU32)return std::nullopt;
    ConstBufferAddr h{};h.index=v.node->Arg(0).U32();h.offset=v.node->Arg(1).U32();return h;
}
std::optional<ConstBufferAddr> IntersectHandleExpressions(ConstBufferAddr,ConstBufferAddr) {
    return std::nullopt;
}
u32 VariableHandleBits(const ConstBufferAddr& h) {return h.primary_mask;}
std::optional<ConstBufferAddr> PruneDeadHandlePair(ConstBufferAddr h) {return h;}
void AppendTextureHandleMask(u32& mask,u32,u32 bits) {mask&=bits;}
std::optional<ConstBufferAddr> CompileAnd(IR::Inst* inst,Environment& env) {
    const HostTranslateInfo host_info{};const IR::Block* block=nullptr;
    switch(inst->GetOpcode()) {
__AND_OWNER__
    default:return std::nullopt;
    }
}
void Check(bool ok,const char* msg) {
    if(!ok){std::fprintf(stderr,"%s\n",msg);std::exit(17);}
}
bool Reject(IR::Inst& op,Environment& env){
    try{(void)CompileAnd(&op,env);}
    catch(const NotImplementedException&){return true;}
    return false;
}
int main(){
    using namespace IR;
    Inst bank1{Opcode::GetCbufU32,{Value::Imm(1),Value::Imm(32)}};
    Inst bank5{Opcode::GetCbufU32,{Value::Imm(5),Value::Imm(32)}};
    Inst cycle{Opcode::Cycle,{}}, unsupported{Opcode::Unsupported,{}};
    Inst right{Opcode::BitwiseAnd32,{Value::From(cycle),Value::From(bank1)}};
    Inst left{Opcode::BitwiseAnd32,{Value::From(bank1),Value::From(cycle)}};
    Inst ordinary{Opcode::BitwiseAnd32,{Value::From(bank5),Value::From(bank1)}};
    Inst no_mask{Opcode::BitwiseAnd32,{Value::From(cycle),Value::From(bank5)}};
    Inst invalid{Opcode::BitwiseAnd32,{Value::From(unsupported),Value::From(bank1)}};
    Environment env{};
    try{
        const auto a=CompileAnd(&right,env),b=CompileAnd(&left,env);
        Check(a && b && a->index==IMMEDIATE_HANDLE_CBUF_INDEX &&
              b->index==IMMEDIATE_HANDLE_CBUF_INDEX && a->offset==0 && b->offset==0,
              "FC27_AND_BANK1_ZERO_FALLBACK");
    }catch(const NotImplementedException&){Check(false,"FC27_AND_BANK1_ZERO_FALLBACK");}
    const auto normal=CompileAnd(&ordinary,env);
    Check(normal && normal->index==5 && normal->primary_mask==0,
          "FC27_AND_NORMAL_CBUF_OWNER_PRESERVED");
    env.bank1=~u32{0};
    Check(Reject(right,env)&&Reject(left,env),"FC27_AND_NONZERO_CYCLE_REJECT");
    env.bank1=0;
    Check(Reject(no_mask,env),"FC27_AND_NO_BANK1_REJECT");
    Check(Reject(invalid,env),"FC27_AND_UNSUPPORTED_REJECT");
    std::puts("FC27_AND_MASK_CYCLE_SELECTED_CPP_PASS");
}
"""
def compile_and_run(cxx, code, expected_ok):
    with tempfile.TemporaryDirectory(prefix="fc27-and-mask-") as directory:
        src_file=Path(directory)/"and.cpp"
        exe=Path(directory)/"and"
        src_file.write_text(and_fixture.replace("__AND_OWNER__",code))
        subprocess.run([cxx,"-std=c++20","-O2","-Wall","-Wextra","-Werror",
                        "-fsanitize=undefined","-fno-sanitize-recover=all",
                        str(src_file),"-o",str(exe)],check=True,timeout=90)
        result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=30)
        if expected_ok:
            assert result.returncode==0 and "FC27_AND_MASK_CYCLE_SELECTED_CPP_PASS" in result.stdout, result.stderr
        else:
            assert result.returncode==17 and "FC27_AND_BANK1_ZERO_FALLBACK" in result.stderr, result.stderr
for cc in ("g++","clang++"):
    assert shutil.which(cc),cc
    compile_and_run(cc,selected_and,True)
compile_and_run("clang++",old_and_mutant,False)
print("FC27_AND_MASK_CYCLE_SELECTED_CPP_PASS gcc=1 clang=1 old_mutant=DETECTED PS5=NOT_TESTED")
