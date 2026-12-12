#!/usr/bin/env python3
"""Compile/exercise the selected Maxwell AND32 canonicalizer, not a copied implementation.

Proof: IR semantics and identity/annihilator handling only; not a FC27 shader
replay, SPIR-V proof, native build or game rendering test.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
src=(ROOT/"encore-active/eden/src/shader_recompiler/ir_opt/constant_propagation_pass.cpp").read_text()
start=src.index("void FoldBitwiseAnd32(IR::Inst& inst) {")
stop=src.index("\nvoid FoldISub32(IR::Inst& inst) {",start)
actual=src[start:stop]
assert src.count("return FoldBitwiseAnd32(inst);")==1
assert src.count("void FoldBitwiseAnd32(IR::Inst& inst) {")==1
assert "inst.HasAssociatedPseudoOperation()" in actual
assert "mask.U32() == 0" in actual
assert "mask.U32() == ~u32{0}" in actual

cpp=r"""
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
using u32=std::uint32_t;
namespace IR {
struct Value {
    bool immediate{};
    u32 value{};
    Value() = default;
    explicit Value(u32 n): immediate(true),value(n) {}
    static Value Var(u32 id) {Value v; v.value=id; return v;}
    bool IsImmediate() const {return immediate;}
    u32 U32() const {assert(immediate); return value;}
    Value Resolve() const {return *this;}
    bool operator==(const Value&) const = default;
};
struct Inst {
    std::array<Value,2> values{};
    bool pseudo{};
    std::optional<Value> result{};
    Value Arg(std::size_t n) const {return values.at(n);}
    bool AreAllArgsImmediates() const {return values[0].IsImmediate() && values[1].IsImmediate();}
    bool HasAssociatedPseudoOperation() const {return pseudo;}
    void ReplaceUsesWith(Value v) {result=v;}
};
}
template<typename F>
bool FoldWhenAllImmediates(IR::Inst& inst,F&& f) {
    if(!inst.AreAllArgsImmediates()||inst.HasAssociatedPseudoOperation()) return false;
    inst.ReplaceUsesWith(IR::Value{f(inst.Arg(0).U32(),inst.Arg(1).U32())});
    return true;
}
""" + actual + r"""
int main() {
    using IR::Value; using IR::Inst;
    const auto variable=Value::Var(19), another=Value::Var(20);
    const auto expect=[&](Value a,Value b,std::optional<Value> expected,bool pseudo=false) {
        Inst t{{a,b},pseudo};
        FoldBitwiseAnd32(t);
        assert(t.result == expected);
    };
    for (u32 a=0;a<256;++a)
        for (u32 b=0;b<256;++b)
            expect(Value{a},Value{b},Value{a&b});
    expect(variable,Value{0},Value{0});
    expect(Value{0},variable,Value{0});
    expect(variable,Value{~u32{0}},variable);
    expect(Value{~u32{0}},variable,variable);
    expect(variable,variable,variable);
    expect(variable,another,std::nullopt);
    expect(variable,Value{7},std::nullopt);
    expect(Value{7},variable,std::nullopt);
    expect(variable,Value{0},std::nullopt,true);
    expect(variable,variable,std::nullopt,true);
    expect(Value{23},Value{42},std::nullopt,true);
}
"""
compilers=[x for x in ("clang++","g++") if shutil.which(x)]
assert len(compilers)==2
with tempfile.TemporaryDirectory(prefix="fc27-neutral-and-") as directory:
    path=Path(directory)
    source=path/"selected.cpp";source.write_text(cpp)
    for cc in compilers:
        binary=path/cc.replace("+","p")
        run=subprocess.run([cc,"-std=c++20","-O2","-Wall","-Wextra","-Werror",
            "-pedantic","-fsanitize=undefined","-fno-sanitize-recover=all",
            "-UNDEBUG",str(source),"-o",str(binary)],
            capture_output=True,text=True,timeout=60)
        assert run.returncode==0,(cc,run.stderr[-3000:])
        executed=subprocess.run([str(binary)],capture_output=True,text=True,timeout=25)
        assert executed.returncode==0,(cc,executed.stderr[-3000:])
print("FC27_NEUTRAL_AND32_HOST_PASS immediate_pairs=65536 dynamic_zero=2 "
      "identity=3 flags=3 clang=1 gcc=1 ubsan=1 game_proof=0")
