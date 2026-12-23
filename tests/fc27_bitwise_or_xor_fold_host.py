#!/usr/bin/env python3
"""Compile exact selected OR32/XOR32 fold implementations, including safety negatives.

This qualifies bitwise identities in the active Maxwell compiler; it is NOT
a replay of a FC27 shader, Vulkan frame or PS5 build.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
src=(root/"encore-active/eden/src/shader_recompiler/ir_opt/constant_propagation_pass.cpp").read_text()
start=src.index("void FoldBitwiseOr32(IR::Inst& inst) {")
stop=src.index("\n// A dynamic word masked to zero",start)
actual=src[start:stop]
assert src.count("void FoldBitwiseOr32(IR::Inst& inst) {")==1
assert src.count("void FoldBitwiseXor32(IR::Inst& inst) {")==1
assert "inst.HasAssociatedPseudoOperation()" in actual
assert "ReadCbuf" not in actual and "TryGetConstant" not in actual
assert src.count("return FoldBitwiseOr32(inst);")==1
assert src.count("return FoldBitwiseXor32(inst);")==1
assert actual.count("inst.HasAssociatedPseudoOperation()")==2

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
    explicit Value(u32 n): immediate(true), value(n) {}
    static Value Var(u32 id) {Value v; v.value=id; return v;}
    bool IsImmediate() const {return immediate;}
    u32 U32() const {assert(immediate);return value;}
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
    if (!inst.AreAllArgsImmediates() || inst.HasAssociatedPseudoOperation()) return false;
    inst.ReplaceUsesWith(IR::Value{f(inst.Arg(0).U32(),inst.Arg(1).U32())});
    return true;
}
""" + actual + r"""
int main() {
    using IR::Value;using IR::Inst;
    const Value x=Value::Var(19), y=Value::Var(20);
    const auto or_expect=[&](Value a,Value b,std::optional<Value> expected,bool pseudo=false) {
        Inst t{{a,b},pseudo}; FoldBitwiseOr32(t); assert(t.result == expected);
    };
    const auto xor_expect=[&](Value a,Value b,std::optional<Value> expected,bool pseudo=false) {
        Inst t{{a,b},pseudo}; FoldBitwiseXor32(t); assert(t.result == expected);
    };
    for (u32 a=0;a<256;++a)
        for (u32 b=0;b<256;++b) {
            or_expect(Value{a},Value{b},Value{a|b});
            xor_expect(Value{a},Value{b},Value{a^b});
        }
    or_expect(x,Value{0},x); or_expect(Value{0},x,x);
    or_expect(x,Value{~u32{0}},Value{~u32{0}});
    or_expect(Value{~u32{0}},x,Value{~u32{0}});
    or_expect(x,x,x);
    or_expect(x,y,std::nullopt);
    or_expect(x,Value{7},std::nullopt);
    or_expect(Value{7},x,std::nullopt);
    or_expect(x,Value{0},std::nullopt,true);
    or_expect(x,x,std::nullopt,true);
    or_expect(x,Value{~u32{0}},std::nullopt,true);
    or_expect(Value{23},Value{42},std::nullopt,true);
    xor_expect(x,Value{0},x);xor_expect(Value{0},x,x);
    xor_expect(x,x,Value{0});
    xor_expect(x,y,std::nullopt);
    xor_expect(x,Value{7},std::nullopt);
    xor_expect(Value{7},x,std::nullopt);
    xor_expect(x,Value{0},std::nullopt,true);
    xor_expect(x,x,std::nullopt,true);
    xor_expect(Value{23},Value{42},std::nullopt,true);
}
"""
compilers=[x for x in ("clang++","g++") if shutil.which(x)]
assert len(compilers)==2,compilers
with tempfile.TemporaryDirectory(prefix="fc27-neutral-or-xor-") as directory:
    src_file=Path(directory)/"selected.cpp";src_file.write_text(cpp)
    for cc in compilers:
        for optimization in ("-O0","-O2"):
            binary=Path(directory)/(cc.replace("+","p")+optimization.replace("-",""))
            build=subprocess.run([cc,"-std=c++20",optimization,"-Wall","-Wextra","-Werror",
                "-pedantic","-fsanitize=undefined","-fno-sanitize-recover=all",
                "-UNDEBUG",str(src_file),"-o",str(binary)],
                capture_output=True,text=True,timeout=60)
            assert build.returncode==0,(cc,optimization,build.stderr[-4000:])
            run=subprocess.run([str(binary)],capture_output=True,text=True,timeout=25)
            assert run.returncode==0,(cc,optimization,run.stderr[-4000:])
            print(f"FC27_OR_XOR_CXX_PASS compiler={cc} opt={optimization}")
print("FC27_OR_XOR_SOURCE_PASS pairs_per_operation=65536 dynamic_identity=1 pseudo_preserved=1 cbuf_specialization=0 ps5=NOT_TESTED")
