#!/usr/bin/env python3
"""Exercise the selected bindless AND32 branch with a contextual zero mask.

The exact maintained C++ switch case is compiled, not copied. The mock resolver
models the documented output of ResolveTextureHandleValue for a proved
SelectU32/Phi/vector lane; it is not a full FC27 guest shader replay.
"""
from pathlib import Path
import shutil
import json
import re
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
src=(root/"encore-active/eden/src/shader_recompiler/ir_opt/texture_pass.cpp").read_text()
start=src.index("    case IR::Opcode::BitwiseAnd32: {")
end=src.index("    case IR::Opcode::CompositeExtractU32x2: {",start)
actual=src[start:end]
assert src.count("    case IR::Opcode::BitwiseAnd32: {")==1
assert actual.count("std::optional<ConstBufferAddr> lhs;")==2
assert actual.count("Cyclic bindless handle expression is not implemented")==2
# The source-extracted case and the ACTUAL TrackCached throw must agree.
# The historical fixture had a different hardcoded fake exception and
# silently made the zero-mask fallback look functional.
track_scope=src[src.index("static inline std::optional<ConstBufferAddr> TrackCached("):
                src.index("std::optional<ConstBufferAddr> TryGetConstBuffer(", 
                          src.index("static inline std::optional<ConstBufferAddr> TrackCached("))]
match=re.search(r'throw NotImplementedException\("([^"]+)"\);',track_scope)
assert match, "live active-path exception missing"
active_reason=match.group(1)
assert active_reason=="Cyclic bindless handle expression",active_reason
# NotImplementedException appends this suffix inside its real constructor.
# A std::runtime_error stand-in hid the fact that the previous "fix"
# doubled that suffix and BROKE the production catch and retry policy.
exception_header=(root/"encore-active/eden/src/shader_recompiler/exception.h").read_text()
owner=exception_header[exception_header.index("class NotImplementedException"):]
suffix_match=re.search(r'Append\("([^"]+)"\);',owner)
assert suffix_match, "real exception suffix missing"
suffix=suffix_match.group(1)
assert suffix==" is not implemented",suffix
full_reason=active_reason+suffix
assert full_reason in actual, "AND32 catch rejects real exception message"
retry=(root/"encore-active/eden/src/video_core/renderer_vulkan/guest_shader_retry_policy.h").read_text()
assert f'reason == "{full_reason}"' in retry, "shader retry ABI mismatch"
assert actual.count("std::string_view{exception.what()}")==2
assert actual.index("lhs = TrackCached(op1, env, host_info, block)") < actual.index("if (!lhs) throw")
assert "#include <string_view>" in src
assert "ResolveTextureHandleValue(inst->Arg(0), block)" in actual
assert "ResolveTextureHandleValue(inst->Arg(1), block)" in actual
# A proved static Select/Phi/vector lane can turn a non-immediate operand
# into an immediate only in the texture-tracking block context.
assert "IR::Value ResolveTextureHandleValue(IR::Value value, const IR::Block* block)" in src
assert "if (condition.IsImmediate())" in src and "ResolveConditionalPhi(value, block)" in src
guard_start=actual.index("        // Even a zero-masked handle")
guard_end=actual.index("        if (!lhs) throw NotImplementedException",guard_start)
guard=actual[guard_start:guard_end]
original="        std::optional lhs{TrackCached(op1, env, host_info, block)};\n"
assert actual.count(guard)==1 and actual.count(original)==0
mutant_cycle=actual.replace(guard,original,1)
mutant_provenance=actual.replace(guard,
    "        if (op2.IsImmediate() && op2.U32() == 0) return LiteralHandle(0);\n"+original,1)
bank1_condition="mask && *mask == 0"
assert actual.count(bank1_condition)==2
mutant_bank1=actual.replace(bank1_condition,"mask && *mask == ~u32{0}",2)
# The first (bank-1) exception guard must stay: only the later exact
# literal-zero recovery is mutated in these two negative probes.
assert mutant_cycle.count("std::string_view{exception.what()}")==1
assert mutant_provenance.count("std::string_view{exception.what()}")==1

cpp=r"""
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
using u32=std::uint32_t;
struct NotImplementedException : std::runtime_error {
    explicit NotImplementedException(const char* msg)
        : std::runtime_error(std::string{msg} + "__REAL_SUFFIX__") {}
};
namespace IR {
struct Block {};
enum class Opcode { BitwiseAnd32 };
struct Value {
    enum class Kind { Immediate, Dynamic, Cyclic, ContextualZero, Unsupported, Bank1Zero, Bank1Nonzero };
    Kind kind{Kind::Immediate};
    u32 word{};
    Value() = default;
    explicit Value(u32 raw): kind(Kind::Immediate),word(raw) {}
    static Value Tagged(Kind kind) {Value value;value.kind=kind;return value;}
    bool IsImmediate() const {return kind==Kind::Immediate;}
    u32 U32() const {assert(IsImmediate());return word;}
};
struct Inst {
    std::array<Value,2> operands{};
    Value Arg(std::size_t n) const {return operands.at(n);}
    Opcode GetOpcode() const {return Opcode::BitwiseAnd32;}
};
}
struct Environment {};
struct HostTranslateInfo {};
struct ConstBufferAddr {
    u32 index{},offset{},literal_bits{},primary_mask{~u32{0}},shift_left{},
        secondary_mask{~u32{0}},secondary_shift_left{};
    bool has_secondary{};
};
constexpr u32 IMMEDIATE_HANDLE_CBUF_INDEX=~u32{0};
unsigned tracks{};
ConstBufferAddr LiteralHandle(u32 raw) {
    return {.index=IMMEDIATE_HANDLE_CBUF_INDEX,.offset=raw};
}
IR::Value ResolveTextureHandleValue(IR::Value value,const IR::Block* block) {
    if (value.kind==IR::Value::Kind::ContextualZero && block) {
        return IR::Value{u32{0}};
    }
    return value;
}
std::optional<ConstBufferAddr> TrackCached(
    const IR::Value& value, Environment&, const HostTranslateInfo&, const IR::Block*) {
    ++tracks;
    if (value.kind==IR::Value::Kind::Cyclic) {
        throw NotImplementedException(__TRACK_CYCLIC_REASON__);
    }
    if (value.kind==IR::Value::Kind::Unsupported) {
        throw NotImplementedException("Unsupported bindless handle");
    }
    if (value.IsImmediate()) return LiteralHandle(value.U32());
    if (value.kind==IR::Value::Kind::Bank1Zero ||
        value.kind==IR::Value::Kind::Bank1Nonzero)
        return ConstBufferAddr{.index=1,.offset=0x40};
    return ConstBufferAddr{.index=2,.offset=0x100,.literal_bits=0x40};
}
std::optional<u32> TryGetConstant(IR::Value& value,Environment&) {
    if (value.kind==IR::Value::Kind::Bank1Zero) return 0U;
    if (value.kind==IR::Value::Kind::Bank1Nonzero) return 0xffU;
    return std::nullopt;
}
std::optional<ConstBufferAddr> IntersectHandleExpressions(
    const ConstBufferAddr&, const ConstBufferAddr&) {
    return std::nullopt;
}
void AppendTextureHandleMask(u32& target,u32,const u32 mask) {target &= mask;}
std::optional<ConstBufferAddr> Probe(const IR::Inst* inst,
    Environment& env,const HostTranslateInfo& host_info,const IR::Block* block) {
    switch (inst->GetOpcode()) {
__EXACT_MAINTAINED_CASE__
    default: return std::nullopt;
    }
}
int main() {
    Environment env{};HostTranslateInfo info{};IR::Block block{};
    using V=IR::Value;
    const auto poison=V::Tagged(V::Kind::Cyclic);
    const auto zero=V::Tagged(V::Kind::ContextualZero);
    const auto dynamic=V::Tagged(V::Kind::Dynamic);
    const auto unsupported=V::Tagged(V::Kind::Unsupported);
    const auto bank1zero=V::Tagged(V::Kind::Bank1Zero);
    const auto bank1nonzero=V::Tagged(V::Kind::Bank1Nonzero);
    const auto expect_zero=[&](V a,V b) {
        tracks=0;
        const IR::Inst inst{{a,b}};
        const auto result=Probe(&inst,env,info,&block);
        if (!result || result->index!=IMMEDIATE_HANDLE_CBUF_INDEX ||
            result->offset!=0 || tracks!=1)
            throw NotImplementedException("zero cycle did not resolve exactly");
    };
    try {
        // A zero mask is NOT permission to forget a valid dynamic CBUF.
        const IR::Inst provenance{{dynamic,V{0}}};
        tracks=0;
        const auto preserved=Probe(&provenance,env,info,&block);
        if (!preserved || preserved->index!=2 || preserved->offset!=0x100 ||
            preserved->primary_mask!=0 || preserved->literal_bits!=0 || tracks!=1)
            throw NotImplementedException("CBUF zero provenance lost");
        expect_zero(poison,V{0});
        expect_zero(V{0},poison);
        expect_zero(poison,zero);
        expect_zero(zero,poison);
        for (const auto& pair : std::array<std::array<V,2>,2>{{ {poison,bank1zero},
                                                                 {bank1zero,poison} }}) {
            tracks=0;
            const IR::Inst inst{{pair[0],pair[1]}};
            const auto recovered=Probe(&inst,env,info,&block);
            if (!recovered || recovered->index!=IMMEDIATE_HANDLE_CBUF_INDEX ||
                recovered->offset!=0 || tracks<2)
                throw NotImplementedException("bank1 zero cyclic recovery failed");
        }
    } catch (const NotImplementedException&) {
        std::fputs("FC27_BINDLESS_CONTEXT_ZERO_REGRESSION\n",stderr);
        return 17;
    }
    // A different unsupported expression must still be rejected.
    const IR::Inst other_failure{{unsupported,V{0}}};
    bool denied=false;
    try { (void)Probe(&other_failure,env,info,&block); }
    catch (const NotImplementedException& e) {
        denied=std::string_view{e.what()}=="Unsupported bindless handle__REAL_SUFFIX__";
    }
    assert(denied);
    // A nonzero mask is NOT permission to discard a cyclic source.
    const IR::Inst still_cyclic{{poison,V{0xff}}};
    bool rejected=false;
    try { (void)Probe(&still_cyclic,env,info,&block); }
    catch (const NotImplementedException&) {rejected=true;}
    assert(rejected);
    for (const auto& pair : std::array<std::array<V,2>,2>{{ {poison,bank1nonzero},
                                                             {bank1nonzero,poison} }}) {
        const IR::Inst inst{{pair[0],pair[1]}};
        rejected=false;
        try { (void)Probe(&inst,env,info,&block); }
        catch (const NotImplementedException&) {rejected=true;}
        assert(rejected);
    }
    // Without a proved control-flow arm, the apparent zero is not known.
    const IR::Inst unresolved{{poison,zero}};
    rejected=false;
    try { (void)Probe(&unresolved,env,info,nullptr); }
    catch (const NotImplementedException&) {rejected=true;}
    assert(rejected);
    // A non-cyclic unsupported operand cannot be hidden by bank-1 zero.
    const IR::Inst masked_unsupported{{unsupported,bank1zero}};
    rejected=false;
    try { (void)Probe(&masked_unsupported,env,info,&block); }
    catch (const NotImplementedException&) {rejected=true;}
    assert(rejected);
    // Nonzero dynamic masking must keep its exact bit mask.
    const IR::Inst masked{{dynamic,V{0xff}}};
    tracks=0;
    const auto result=Probe(&masked,env,info,&block);
    assert(result && result->index==2 && result->offset==0x100);
    assert(result->primary_mask==0xff && result->literal_bits==0x40);
    assert(tracks==1);
    // Two genuinely distinct dynamic expressions remain unsupported.
    const IR::Inst two_variables{{dynamic,dynamic}};
    rejected=false;
    try { (void)Probe(&two_variables,env,info,&block); }
    catch (const NotImplementedException&) {rejected=true;}
    assert(rejected);
    std::puts("FC27_BINDLESS_CONTEXT_ZERO_PASS masks=4 bank1_zero=2 bank1_nonzero_reject=2 cbuf_provenance=1 cycle_negative=1 unrelated_error_rejected=1 ps5=NOT_TESTED");
}
"""
# Compile the actual live throw reason, never a conveniently-correct mock.
cpp=cpp.replace("__TRACK_CYCLIC_REASON__",json.dumps(active_reason))
cpp=cpp.replace("__REAL_SUFFIX__",suffix)
# Mutate only the tracked throw, not the C++ suffix constructor.
mismatch_cpp=cpp.replace("throw NotImplementedException("+json.dumps(active_reason)+");",
                          "throw NotImplementedException("+json.dumps(full_reason)+");",1)
assert cpp!=mismatch_cpp and "__TRACK_CYCLIC_REASON__" not in cpp
assert "__REAL_SUFFIX__" not in cpp
compilers=[x for x in ("clang++","g++") if shutil.which(x)]
assert len(compilers)==2,compilers
with tempfile.TemporaryDirectory(prefix="fc27-context-zero-") as directory:
    p=Path(directory)
    for cc in compilers:
        for label,branch,expected,harness in (("current",actual,0,cpp),
                                     ("negative_cycle",mutant_cycle,17,cpp),
                                     ("negative_provenance",mutant_provenance,17,cpp),
                                     ("negative_bank1_cycle",mutant_bank1,17,cpp),
                                     ("negative_exception_abi",actual,17,mismatch_cpp)):
            source=p/(cc.replace("+","p")+label+".cpp")
            source.write_text(harness.replace("__EXACT_MAINTAINED_CASE__",branch))
            binary=p/(cc.replace("+","p")+label)
            build=subprocess.run([cc,"-std=c++20","-O1","-Wall","-Wextra","-Werror",
                "-pedantic","-fsanitize=undefined","-fno-sanitize-recover=all",
                "-UNDEBUG",str(source),"-o",str(binary)],
                capture_output=True,text=True,timeout=60)
            assert build.returncode==0,(cc,label,build.stderr[-4000:])
            run=subprocess.run([str(binary)],capture_output=True,text=True,timeout=20)
            assert run.returncode==expected,(cc,label,run.returncode,run.stderr[-2000:])
            if label.startswith("negative"):
                assert "FC27_BINDLESS_CONTEXT_ZERO_REGRESSION" in run.stderr
            else:
                assert "FC27_BINDLESS_CONTEXT_ZERO_PASS" in run.stdout
            print("FC27_BINDLESS_CONTEXT_ZERO",cc,label,"PASS")
