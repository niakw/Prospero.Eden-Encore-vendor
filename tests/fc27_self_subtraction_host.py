#!/usr/bin/env python3
"""Source-extracted ISub32 x-x identity and pseudo-flag safety witness.

Compiles the exact selected C++ FoldISub32 under Clang and GCC/UBSan, not a
mock reimplementation. No guest shader bytes or PS5 gameplay are represented.
"""
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "encore-active/eden/src/shader_recompiler/ir_opt/"
          "constant_propagation_pass.cpp").read_text()
start = source.index("void FoldISub32(IR::Inst& inst) {")
stop = source.index("\nvoid FoldSelect(IR::Inst& inst) {", start)
actual = source[start:stop]
self_fold = (
    "    // x - x is exactly zero for any 32-bit SSA value, including changing CBUF\n"
    "    // sources and loop-carried values. Never fold through a carry/overflow\n"
    "    // pseudo-operation that still depends on this instruction.\n"
    "    if (inst.HasAssociatedPseudoOperation()) return;\n"
    "    if (inst.Arg(0).Resolve() == inst.Arg(1).Resolve()) {\n"
    "        inst.ReplaceUsesWith(IR::Value{u32{0}});\n"
    "        return;\n"
    "    }\n"
)
assert actual.count(self_fold) == 1
assert source.count("return FoldISub32(inst);") == 1
assert "const auto equal_cbuf" in actual
assert "if (equal_cbuf(add_cbuf, inst_cbuf))" in actual

stub = r"""
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
using u32 = std::uint32_t;
namespace IR {
enum class Opcode { Other, GetCbufU32, IAdd32 };
struct Inst;
struct Value {
    bool immediate{};
    u32 value{};
    Inst* instruction{};
    Value() = default;
    explicit Value(u32 n): immediate{true}, value{n} {}
    static Value Var(Inst& inst) {
        Value v;
        v.instruction = &inst;
        return v;
    }
    bool IsImmediate() const { return immediate; }
    u32 U32() const { assert(immediate); return value; }
    Inst* InstRecursive() const { assert(!immediate); return instruction; }
    Value Resolve() const { return *this; }
    bool operator==(const Value&) const = default;
};
struct Inst {
    Opcode opcode{Opcode::Other};
    std::array<Value,2> operands{};
    bool pseudo{};
    std::optional<Value> result{};
    Inst() = default;
    Inst(Opcode op, Value a={}, Value b={}, bool ps=false):
        opcode{op}, operands{{a,b}}, pseudo{ps} {}
    Value Arg(std::size_t n) const { return operands.at(n); }
    Opcode GetOpcode() const { return opcode; }
    bool AreAllArgsImmediates() const {
        return operands[0].IsImmediate() && operands[1].IsImmediate();
    }
    bool HasAssociatedPseudoOperation() const { return pseudo; }
    void ReplaceUsesWith(Value v) { result = v; }
};
}
template <typename F>
bool FoldWhenAllImmediates(IR::Inst& inst, F&& f) {
    if (!inst.AreAllArgsImmediates() || inst.HasAssociatedPseudoOperation())
        return false;
    inst.ReplaceUsesWith(IR::Value{f(inst.Arg(0).U32(),inst.Arg(1).U32())});
    return true;
}
"""
test = r"""
int main() {
    using IR::Value;
    using IR::Inst;
    using IR::Opcode;
    Inst x{}, y{};
    Inst cbuf_a{Opcode::GetCbufU32,Value{1},Value{32}};
    Inst cbuf_equal{Opcode::GetCbufU32,Value{1},Value{32}};
    Inst cbuf_other{Opcode::GetCbufU32,Value{1},Value{36}};
    Inst added{Opcode::IAdd32,Value{8},Value::Var(cbuf_a)};
    const auto run = [](Value a, Value b, std::optional<Value> expected,
                        bool pseudo=false) {
        Inst minus{Opcode::Other,a,b,pseudo};
        FoldISub32(minus);
        assert(minus.result == expected);
    };
    for (u32 a=0;a<256;++a)
        for (u32 b=0;b<256;++b)
            run(Value{a},Value{b},Value{a-b});
    // NEW: dynamically supplied but identical SSA values cannot differ on a draw.
    run(Value::Var(x),Value::Var(x),Value{0});
    run(Value::Var(y),Value::Var(y),Value{0});
    run(Value::Var(added),Value::Var(added),Value{0});
    // The existing compiler's distinct CBUF-equivalence and affine patterns stay live.
    run(Value::Var(cbuf_a),Value::Var(cbuf_equal),Value{0});
    run(Value::Var(added),Value::Var(cbuf_equal),Value{8});
    // Distinct SSA sources must not be collapsed based on today's CBUF contents.
    run(Value::Var(x),Value::Var(y),std::nullopt);
    run(Value::Var(cbuf_a),Value::Var(cbuf_other),std::nullopt);
    run(Value::Var(x),Value{0},std::nullopt);
    run(Value{0},Value::Var(x),std::nullopt);
    // Associated carry/overflow pseudo-ops must retain the producer.
    run(Value::Var(x),Value::Var(x),std::nullopt,true);
    run(Value::Var(cbuf_a),Value::Var(cbuf_equal),std::nullopt,true);
    run(Value{9},Value{9},std::nullopt,true);
    run(Value::Var(added),Value::Var(cbuf_equal),std::nullopt,true);
}
"""

compilers = [cc for cc in ("clang++","g++") if shutil.which(cc)]
assert len(compilers)==2
with tempfile.TemporaryDirectory(prefix="maxwell-self-subtraction-") as folder:
    folder=Path(folder)
    for cc in compilers:
        for opt in ("-O0","-O2"):
            def check(selected, expected):
                cpp=folder/"source.cpp"
                exe=folder/"source-bin"
                cpp.write_text(stub+selected+"\n"+test)
                run=subprocess.run([cc,"-std=c++20",opt,"-Wall","-Wextra","-Werror",
                                    "-pedantic","-fsanitize=undefined",
                                    "-fno-sanitize-recover=all","-UNDEBUG",
                                    str(cpp),"-o",str(exe)],
                                   text=True,capture_output=True,timeout=60)
                assert run.returncode == 0,(cc,opt,run.stderr[-2000:])
                outcome=subprocess.run([str(exe)],capture_output=True,text=True,timeout=30)
                assert (outcome.returncode == 0) == expected, (
                    cc,opt,"expected",expected,"exit",outcome.returncode,outcome.stderr[-2000:])
            check(actual,True)
            # Old source must FAIL: it leaves dynamic x-x uncanonicalized.
            check(actual.replace(self_fold,"",1),False)
print("MAXWELL_SELF_SUB32_HOST_PASS immediate_pairs=65536 dynamic_self=3 "
      "cbuf_affine=2 negatives=4 pseudo_flags=4 clang=1 gcc=1 o0=1 o2=1 "
      "ubsan=1 predecessor_detected=1 ps5_gameplay=NOT_TESTED")
