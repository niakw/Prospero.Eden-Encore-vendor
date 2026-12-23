#!/usr/bin/env python3
"""Source-pinned 64-bit CBUF extraction: validate exact active upper/lower lanes.

This is a C++ host fixture, NOT a recorded FC27 shader or PS5 gameplay test.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
src=(ROOT/"encore-active/eden/src/shader_recompiler/ir_opt/texture_pass.cpp").read_text()
owner=src.index("std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* inst, Environment& env, const HostTranslateInfo& host_info, const IR::Block* block) {")
anchor=src.index("    case IR::Opcode::BitwiseAnd32: {",owner)
assert src[owner:].count("    case IR::Opcode::BitwiseAnd32: {")==1
start=src.index("    case IR::Opcode::CompositeExtractU32x2: {",anchor)
end=src.index("    case IR::Opcode::CompositeExtractU32x3:",start)
selected=src[start:end]
for proof in ("source->GetOpcode() == IR::Opcode::GetCbufU32x2",
              "word->offset += 4U;", "if (element.U32() == 1)",
              "element.U32() < 2", "if (!word) return std::nullopt;"):
    assert proof in selected,proof
start=src.index("u32 DynamicDescriptorCount(")
end=src.index("// The elements a dynamic offset",start)
count_helper=src[start:end]
assert count_helper.count("max_cbuf_bytes - base_offset")==1
# The upper lane does not consume another whole eight-byte table slot.
assert "word->count =" not in selected
cpp=r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <stdexcept>
#include <utility>
using u32=std::uint32_t;
constexpr u32 DESCRIPTOR_SIZE=8;
struct NotImplementedException:std::runtime_error {
    using std::runtime_error::runtime_error;
};
namespace IR {
struct Inst;
struct U32 {bool present{};bool IsEmpty()const{return !present;}};
enum class Opcode{CompositeExtractU32x2,GetCbufU32x2,Other};
struct Value {
    enum class Kind{Unknown,Immediate,Node} kind{Kind::Unknown};
    u32 value{};const Inst* node{};
    static Value Imm(u32 v){Value x;x.kind=Kind::Immediate;x.value=v;return x;}
    static Value Node(const Inst* i){Value x;x.kind=Kind::Node;x.node=i;return x;}
    Value Resolve()const{return *this;}
    bool IsImmediate()const{return kind==Kind::Immediate;}
    u32 U32()const{assert(IsImmediate());return value;}
    const Inst* TryInstRecursive()const{return kind==Kind::Node?node:nullptr;}
};
struct Inst {
    Opcode op{};std::array<Value,2> args{};
    Opcode GetOpcode()const{return op;}
    Value Arg(std::size_t n)const{return args.at(n);}
};
struct Block{};
}
struct Environment{
    u32 base{},bank{2},initial_count{7};
    bool dynamic{},reject{};
};
struct HostTranslateInfo{
    u32 max_per_stage_descriptor_sampled_images{16};
    u32 max_descriptor_set_sampled_images{16};
    u32 max_per_stage_resources{16};
};
struct ConstBufferAddr{
    u32 index{},offset{},count{};
    IR::U32 dynamic_offset{};
};
__COUNT_HELPER__
u32 DynamicDescriptorSizeShift(const IR::U32&){return 3;}
u32 DynamicDescriptorIndexLimit(const IR::U32&,u32){return 32;}
std::optional<ConstBufferAddr> TryGetConstBuffer(const IR::Inst* source,
     Environment& env,const HostTranslateInfo&,const IR::Block*){
    assert(source && source->GetOpcode()==IR::Opcode::GetCbufU32x2);
    if(env.reject)return std::nullopt;
    return ConstBufferAddr{.index=env.bank,.offset=env.base,
                           .count=env.initial_count,.dynamic_offset={env.dynamic}};
}
std::optional<ConstBufferAddr> Probe(const IR::Inst* inst,
      Environment& env,const HostTranslateInfo& host_info,const IR::Block* block){
    switch(inst->GetOpcode()){
__ACTUAL_CASE__
    default:return std::nullopt;
    }
}
int main(){
    Environment env{};HostTranslateInfo host{};IR::Block block{};
    const IR::Inst wide{IR::Opcode::GetCbufU32x2,{}};
    const IR::Inst other{IR::Opcode::Other,{}};
    const auto probe=[&](const IR::Inst* source,IR::Value lane){
        const IR::Inst ext{IR::Opcode::CompositeExtractU32x2,
                           {IR::Value::Node(source),lane}};
        return Probe(&ext,env,host,&block);
    };
    env.base=0x104;
    auto lo=probe(&wide,IR::Value::Imm(0));
    auto hi=probe(&wide,IR::Value::Imm(1));
    assert(lo && lo->index==2 && lo->offset==0x104 && lo->count==7);
    assert(hi && hi->index==2 && hi->offset==0x108 && hi->count==7);
    env.dynamic=true;env.base=240;
    env.initial_count=DynamicDescriptorCount(240,3,16);
    assert(env.initial_count==2);
    lo=probe(&wide,IR::Value::Imm(0));
    hi=probe(&wide,IR::Value::Imm(1));
    assert(lo && lo->offset==240 && lo->count==2);
    // Both 8-byte pairs fit: upper words end at 248 and 256.
    assert(hi && hi->offset==244 && hi->count==2);
    env.base=64;env.initial_count=16;
    hi=probe(&wide,IR::Value::Imm(1));
    assert(hi && hi->offset==68 && hi->count==16);
    env.reject=true;
    assert(!probe(&wide,IR::Value::Imm(0)));
    assert(!probe(&wide,IR::Value::Imm(1)));
    env.reject=false;
    unsigned denied=0;
    for(const auto& test:std::array<std::pair<const IR::Inst*,IR::Value>,4>{
         std::pair{&wide,IR::Value::Imm(2)},
         std::pair{&wide,IR::Value::Imm(3)},
         std::pair{&wide,IR::Value{}},
         std::pair{&other,IR::Value::Imm(1)}}){
        try{(void)probe(test.first,test.second);}
        catch(const NotImplementedException&){++denied;}
    }
    assert(denied==4);
    std::puts("FC27_WIDE_CBUF_LANE_PASS fixed=2 shared_pair_extent=1 provenance_negative=4 ps5=NOT_TESTED");
}
'''.replace("__COUNT_HELPER__",count_helper).replace("__ACTUAL_CASE__",selected)
assert "__ACTUAL_CASE__" not in cpp and "__COUNT_HELPER__" not in cpp
mutants={"current":cpp,
         "wrong_lane":cpp.replace("word->offset += 4U;","word->offset += 8U;",1),
         "first_lane_only":cpp.replace("element.U32() < 2","element.U32() == 0",1),
         "wrong_upper_extent":cpp.replace("word->offset += 4U;",
              "word->offset += 4U; if (!word->dynamic_offset.IsEmpty()) "
              "word->count = DynamicDescriptorCount(word->offset,3,16);",1)}
compilers=[x for x in ("clang++","g++") if shutil.which(x)]
assert compilers,"host compiler missing"
with tempfile.TemporaryDirectory(prefix="fc27-wide-cbuf-") as tmp:
    for compiler in compilers:
        for label,content in mutants.items():
            dest=Path(tmp)/(compiler.replace("+","p")+"-"+label)
            dest.with_suffix(".cpp").write_text(content)
            build=subprocess.run([compiler,"-std=c++20","-O1","-Wall","-Wextra","-Werror",
                   "-fsanitize=undefined","-fno-sanitize-recover=all",
                   str(dest.with_suffix(".cpp")),"-o",str(dest)],
                   capture_output=True,text=True,timeout=60)
            assert build.returncode==0,(compiler,label,build.stderr[-2500:])
            run=subprocess.run([str(dest)],capture_output=True,text=True,timeout=15)
            assert (run.returncode==0)==(label=="current"),(compiler,label,run.returncode,run.stderr[-1000:])
            if label=="current":
                assert "FC27_WIDE_CBUF_LANE_PASS" in run.stdout
            print("FC27_WIDE_CBUF_LANE",compiler,label,"PASS")
