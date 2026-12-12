#!/usr/bin/env python3
"""Exercise the selected bindless AND32 branch with a contextual zero mask.

The exact maintained C++ switch case is compiled, not copied. The mock resolver
models the documented output of ResolveTextureHandleValue for a proved
SelectU32/Phi/vector lane; it is not a full FC27 guest shader replay.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
src=(root/"encore-active/eden/src/shader_recompiler/ir_opt/texture_pass.cpp").read_text()
start=src.index("    case IR::Opcode::BitwiseAnd32: {")
end=src.index("    case IR::Opcode::CompositeExtractU32x2: {",start)
actual=src[start:end]
assert src.count("    case IR::Opcode::BitwiseAnd32: {")==1
assert actual.count("if (op2.IsImmediate() && op2.U32() == 0)")==1
assert actual.index("return LiteralHandle(0);") < actual.index("const auto lhs = TrackCached(")
assert "ResolveTextureHandleValue(inst->Arg(0), block)" in actual
assert "ResolveTextureHandleValue(inst->Arg(1), block)" in actual
# A proved static Select/Phi/vector lane can turn a non-immediate operand
# into an immediate only in the texture-tracking block context.
assert "IR::Value ResolveTextureHandleValue(IR::Value value, const IR::Block* block)" in src
assert "if (condition.IsImmediate())" in src and "ResolveConditionalPhi(value, block)" in src
guard_start=actual.index("        // A mask proven zero after")
guard_end=actual.index("        if (!op2.IsImmediate() && !op1.IsImmediate()) {",guard_start)
mutant=actual[:guard_start]+actual[guard_end:]
assert "return LiteralHandle(0);" not in mutant

cpp=r"""
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <utility>
using u32=std::uint32_t;
struct NotImplementedException : std::runtime_error {
    using std::runtime_error::runtime_error;
};
namespace IR {
struct Block {};
enum class Opcode { BitwiseAnd32 };
struct Value {
    enum class Kind { Immediate, Dynamic, Cyclic, ContextualZero };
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
        throw NotImplementedException("Cyclic bindless handle expression");
    }
    if (value.IsImmediate()) return LiteralHandle(value.U32());
    return ConstBufferAddr{.index=2,.offset=0x100,.literal_bits=0x40};
}
std::optional<u32> TryGetConstant(IR::Value&,Environment&) {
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
    const auto expect_zero=[&](V a,V b) {
        tracks=0;
        const IR::Inst inst{{a,b}};
        const auto result=Probe(&inst,env,info,&block);
        assert(result && result->index==IMMEDIATE_HANDLE_CBUF_INDEX);
        assert(result->offset==0 && tracks==0);
    };
    try {
        expect_zero(poison,V{0});
        expect_zero(V{0},poison);
        expect_zero(poison,zero);
        expect_zero(zero,poison);
    } catch (const NotImplementedException&) {
        std::fputs("FC27_BINDLESS_CONTEXT_ZERO_REGRESSION\n",stderr);
        return 17;
    }
    // A nonzero mask is NOT permission to discard a cyclic source.
    const IR::Inst still_cyclic{{poison,V{0xff}}};
    bool rejected=false;
    try { (void)Probe(&still_cyclic,env,info,&block); }
    catch (const NotImplementedException&) {rejected=true;}
    assert(rejected);
    // Without a proved control-flow arm, the apparent zero is not known.
    const IR::Inst unresolved{{poison,zero}};
    rejected=false;
    try { (void)Probe(&unresolved,env,info,nullptr); }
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
    std::puts("FC27_BINDLESS_CONTEXT_ZERO_PASS masks=4 context=1 dynamic=1 cycle_negative=1 cbuf_frozen=0 ps5=NOT_TESTED");
}
"""
compilers=[x for x in ("clang++","g++") if shutil.which(x)]
assert len(compilers)==2,compilers
with tempfile.TemporaryDirectory(prefix="fc27-context-zero-") as directory:
    p=Path(directory)
    for cc in compilers:
        for label,branch,expected in (("current",actual,0),("negative",mutant,17)):
            source=p/(cc.replace("+","p")+label+".cpp")
            source.write_text(cpp.replace("__EXACT_MAINTAINED_CASE__",branch))
            binary=p/(cc.replace("+","p")+label)
            build=subprocess.run([cc,"-std=c++20","-O1","-Wall","-Wextra","-Werror",
                "-pedantic","-fsanitize=undefined","-fno-sanitize-recover=all",
                "-UNDEBUG",str(source),"-o",str(binary)],
                capture_output=True,text=True,timeout=60)
            assert build.returncode==0,(cc,label,build.stderr[-4000:])
            run=subprocess.run([str(binary)],capture_output=True,text=True,timeout=20)
            assert run.returncode==expected,(cc,label,run.returncode,run.stderr[-2000:])
            if label=="negative":
                assert "FC27_BINDLESS_CONTEXT_ZERO_REGRESSION" in run.stderr
            else:
                assert "FC27_BINDLESS_CONTEXT_ZERO_PASS" in run.stdout
            print("FC27_BINDLESS_CONTEXT_ZERO",cc,label,"PASS")
