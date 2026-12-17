#!/usr/bin/env python3
"""Real Ampere SUST lowerer/ISA plus exact active channel-packing helper, host-only."""
from pathlib import Path
import os,subprocess,tempfile
root=Path(__file__).resolve().parents[1]
src=root/"encore-active/eden/src"
lower=(src/"shader_recompiler/frontend/ampere/lower_to_maxwell.h").read_text()
owner=(src/"shader_recompiler/frontend/maxwell/translate/impl/surface_load_store.cpp").read_text()
start=owner.index("IR::Value MakeColor(")
body=owner[start:owner.index("\n}",start)+2]
assert "unsigned mask" in body and "(mask & (1U << component))" in body
assert "color = MakeColor(ir, sust.data_reg, mask);" in owner
assert "(!env.HasNativeInstructions() && mask != 0xf)" in owner
bindless=lower.split("case 0x998:",1)[1].split("case 0xb97:",1)[0]
direct=lower.split("case 0xb9b:",1)[1].split("case 0x213:",1)[0]
assert "(store && dest != 0)" in bindless
assert "channels == 0" in bindless and "data + count > reserved" in bindless
assert "store_mask == 0" in direct and "data + channels > reserved" in direct
assert "dimension == 2" in direct # unreviewed dimensions still fail closed
cpp=r"""
#include <algorithm>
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
void Set(Instruction& i,unsigned bit,unsigned n,unsigned value){
 for(unsigned b=0;b<n;++b){ auto& w=i.words[(bit+b)/32];
  const unsigned m=1U<<((bit+b)%32); w=(w&~m)|(((value>>b)&1U)?m:0U); }
}
Instruction Surface(unsigned dimension,unsigned mode){
 Instruction i{{0x00007b9bU,0,mode,0}};
 Set(i,24,8,2);Set(i,32,8,12);Set(i,40,14,0x10);
 Set(i,54,5,2);Set(i,61,3,dimension);return i;
}
bool Admitted(const Instruction& i){
 std::array<std::uint8_t,16> bytes{};
 for(unsigned w=0;w<4;++w)for(unsigned b=0;b<4;++b)
  bytes[w*4+b]=static_cast<std::uint8_t>(i.words[w]>>(8*b));
 return ProbeProgram(bytes).status==ProbeStatus::Recognized;
}
bool HasStoreMask(const auto& program,unsigned mask){
 return std::any_of(program.instructions.begin(),program.instructions.end(),
  [&](std::uint64_t w){return (w>>56)==0xeb&&((w>>20)&15U)==mask;});
}
int main(){
 for(unsigned mask=1;mask<16;++mask)
  for(unsigned dimension:{0U,1U,3U,4U,5U})
   for(bool strong:{false,true}){
    auto i=Surface(dimension,strong?0x0010a000U:0x00100000U);
    Set(i,72,4,mask);assert(Admitted(i));
    auto p=LowerToMaxwell(std::array{i,EXIT});
    assert(p&&p.required_texture_buffer==2&&HasStoreMask(p,mask));
   }
 Instruction h{{0x0200799cU,0x60000004U,0x00100500U,0x004fe200U}};
 assert(Admitted(h));auto hp=LowerToMaxwell(std::array{h,EXIT});
 assert(hp&&HasStoreMask(hp,5));
 auto z=Surface(1,0x00100000U);Set(z,72,4,0);
 assert(!LowerToMaxwell(std::array{z,EXIT}));
 auto bad=Surface(1,0x00100000U);Set(bad,72,4,15);Set(bad,32,8,245);
 assert(!LowerToMaxwell(std::array{bad,EXIT}));
 Set(bad,32,8,242);assert(LowerToMaxwell(std::array{bad,EXIT}));
 auto dim2=Surface(2,0x00100000U);Set(dim2,72,4,5);
 assert(!LowerToMaxwell(std::array{dim2,EXIT}));
}
"""
colors=r"""
#include <array>
#include <cassert>
#include <cstdint>
using u32=std::uint32_t;
namespace IR {
using Reg=int;
struct U32 { u32 value{}; };
struct Value { std::array<U32,4> channels{}; };
struct IREmitter {
 U32 GetReg(Reg r){return U32{static_cast<u32>(100+r)};}
 U32 Imm32(u32 v){return U32{v};}
 Value CompositeConstruct(U32 a,U32 b,U32 c,U32 d){return Value{{a,b,c,d}};}
};
}
""" + body + r"""
int main(){
 IR::IREmitter ir{};
 for(unsigned mask=1;mask<16;++mask){
  auto color=MakeColor(ir,7,mask);unsigned n=0;
  for(unsigned j=0;j<4;++j){
   const u32 expect=(mask&(1U<<j))?107U+n++:0U;
   assert(color.channels[j].value==expect);
  }
  assert(n==static_cast<unsigned>(__builtin_popcount(mask)));
 }
}
"""
with tempfile.TemporaryDirectory(prefix="encore-ns2-sust-mask-") as directory:
 td=Path(directory)
 for name,code in (("lower",cpp),("colors",colors)):
  (td/(name+".cpp")).write_text(code)
  for opt in ("-O0","-O2"):
   args=[os.environ.get("CXX","c++"),"-std=c++20",opt,"-Wall","-Wextra","-Werror",
    "-fsanitize=undefined","-fno-sanitize-recover=all",
    "-I",str(src),"-I",str(root/"sources/eden/src"),str(td/(name+".cpp"))]
   if name=="lower": args.append(str(src/"shader_recompiler/frontend/ampere/probe.cpp"))
   exe=td/(name+opt)
   job=subprocess.run(args+["-o",str(exe)],capture_output=True,text=True,timeout=90)
   if job.returncode:raise RuntimeError(name+opt+" compile failed:\n"+job.stdout+job.stderr)
   job=subprocess.run([str(exe)],capture_output=True,text=True,timeout=30)
   if job.returncode:raise RuntimeError(name+opt+" execution failed:\n"+job.stdout+job.stderr)
print("NS2_NATIVE_SUST_MASKS_PASS masks=15 dims=5 strong=2 bindless=1 negative=3 lowerer=real O0_O2=1 UBSan=1 PS5=unverified")
