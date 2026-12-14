#!/usr/bin/env python3
"""Exercise real NS2 TSG header + decoder with fake host NVDRV collaborators."""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
src=ROOT/"encore-active/eden/src"
owner=(src/"core/hle/service/nvdrv/devices/nx2_stub_device.h").read_text()
assert owner.count("control_channel(*tsg_owner, request->channel_fd, true)") == 1
assert owner.index("control_channel(*tsg_owner, request->channel_fd, true)") < owner.index("current = *request;")

headers={
"common/common_types.h":"""
#pragma once
#include <cstddef>
#include <cstdint>
using u8=std::uint8_t;
using u32=std::uint32_t;
using u64=std::uint64_t;
using s32=std::int32_t;
""",
"common/swap.h":"""
#pragma once
#include "common/common_types.h"
using u32_le=u32;
using s32_le=s32;
""",
"common/logging.h":"""
#pragma once
template<class... A> void HostTestLog(const A&...) {}
#define LOG_WARNING(category, ...) HostTestLog(__VA_ARGS__)
""",
"core/hle/service/nvdrv/devices/native_gpu_characteristics.h":"""
#pragma once
#include "common/common_types.h"
namespace Service::Nvidia::Devices {
inline constexpr u32 NativeGpuSubcontextCount=64;
}
""",
"core/hle/service/nvdrv/devices/nvdevice.h":"""
#pragma once
#include <span>
#include "common/common_types.h"
namespace Core {struct System{};}
namespace Service::Nvidia {
using DeviceFD=s32;
struct Ioctl {u32 raw;u32 group{};u32 cmd{};};
enum class NvResult {Success,InvalidSize,InvalidState,AlreadyAllocated,
                     InsufficientMemory,BadParameter,NotImplemented};
namespace NvCore {using SessionId=u64;}
namespace Devices {
class nvdevice {
public:
 explicit nvdevice(Core::System&){}
 virtual ~nvdevice()=default;
 virtual NvResult Ioctl1(DeviceFD,Ioctl,std::span<const u8>,std::span<u8>){return NvResult::NotImplemented;}
 virtual NvResult Ioctl2(DeviceFD,Ioctl,std::span<const u8>,std::span<const u8>,std::span<u8>){return NvResult::NotImplemented;}
 virtual NvResult Ioctl3(DeviceFD,Ioctl,std::span<const u8>,std::span<u8>,std::span<u8>){return NvResult::NotImplemented;}
 virtual void OnOpen(NvCore::SessionId,DeviceFD){}
 virtual void OnClose(DeviceFD){}
};
}
}
""",
}
fixture=r"""
#include <array>
#include <cassert>
#include <cstring>
#include <map>
#include "core/hle/service/nvdrv/devices/nx2_stub_device.h"
int main() {
 using namespace Service::Nvidia;
 using namespace Service::Nvidia::Devices;
 Core::System system;
 int controls=0,failures=0;
 std::map<s32,bool> channels{{8,false},{9,false},{10,false}};
 bool refuse_next=false;
 std::map<s32,NvCore::SessionId> owners{};
 auto verify=[&](NvCore::SessionId owner,DeviceFD fd){
     return (owner==42 || owner==43) && channels.contains(fd) &&
            (!owners.contains(fd) || owners.at(fd)==owner);
 };
 auto claim=[&](NvCore::SessionId owner,DeviceFD fd){
     if(!verify(owner,fd)) return false;
     owners.insert_or_assign(fd,owner);
     return true;
 };
 auto release=[&](NvCore::SessionId owner,DeviceFD fd){
     if(owners.contains(fd) && owners.at(fd)==owner) owners.erase(fd);
 };
 auto control=[&](NvCore::SessionId owner,DeviceFD fd,bool enabled){
     assert((owner==42 || owner==43) && channels.contains(fd) &&
            owners.contains(fd) && owners.at(fd)==owner);
     ++controls;
     if(refuse_next){refuse_next=false;++failures;return NvResult::InvalidState;}
     channels[fd]=enabled;
     return NvResult::Success;
 };
 nx2_stub_device tsg(system,"/dev/nvhost-tsg-gpu",verify,control,claim,release);
 tsg.OnOpen(42,2);
 auto bind=[&](nx2_stub_device& owner,s32 fd) {
     std::array<u8,4> req{},out{};
     std::memcpy(req.data(),&fd,sizeof(fd));
     auto status=owner.Ioctl1(2,Ioctl{0xC0045401U},req,out);
     if(status==NvResult::Success) assert(req==out);
     return status;
 };
 // TSG enabled before its first member: the new member must actually
 // become runnable, not simply be recorded in the association table.
 assert(tsg.Ioctl1(2,Ioctl{0x00005403U},{},{})==NvResult::Success);
 assert(controls==0);
 assert(bind(tsg,8)==NvResult::Success);
 assert(channels.at(8)&&controls==1);
 assert(bind(tsg,8)==NvResult::Success && controls==1);

 // Controller refuses: no binding published, and retry calls controller.
 refuse_next=true;
 assert(bind(tsg,9)==NvResult::InvalidState);
 assert(!channels.at(9) && controls==2 && failures==1);
 assert(bind(tsg,9)==NvResult::Success);
 assert(channels.at(9)&&controls==3);
 assert(bind(tsg,9)==NvResult::Success&&controls==3);

 // Disabled/default TSG retains existing behavior until explicit ENABLE.
 nx2_stub_device dormant(system,"/dev/nvhost-tsg-gpu",verify,control,claim,release);
 dormant.OnOpen(43,3);
 // Cross-TSG bind of a live channel must fail before any callback.
 assert(bind(dormant,8)==NvResult::InvalidState && controls==3);
 assert(owners.at(8)==42);
 assert(bind(dormant,10)==NvResult::Success);
 assert(owners.at(10)==43 && !channels.at(10) && controls==3);
 assert(dormant.Ioctl1(2,Ioctl{0x00005403U},{},{})==NvResult::Success);
 assert(channels.at(10)&&controls==4);

 // Reject foreign FD before changing any GPU channel.
 assert(bind(dormant,27)==NvResult::InvalidState && controls==4);
 // The already tested group-wide disable still applies to all members.
 assert(tsg.Ioctl1(2,Ioctl{0x00005404U},{},{})==NvResult::Success);
 assert(!channels.at(8)&&!channels.at(9)&&controls==6);

 // Closing the old TSG releases its real per-channel claim. A new TSG
 // can then own that GPU FD, without carrying forward a stale owner.
 tsg.OnClose(2);
 assert(!owners.contains(8) && !owners.contains(9));
 assert(bind(dormant,8)==NvResult::Success && owners.at(8)==43);
 assert(channels.at(8));

 // A failed active unbind must not unclaim/publish a false detach.
 std::array<u8,4> req{},out{};
 s32 unbound_fd=8;
 std::memcpy(req.data(),&unbound_fd,sizeof(unbound_fd));
 refuse_next=true;
 assert(dormant.Ioctl1(2,Ioctl{0xC0045402U},req,out)==NvResult::InvalidState);
 assert(owners.at(8)==43 && channels.at(8));
 assert(dormant.Ioctl1(2,Ioctl{0xC0045402U},req,out)==NvResult::Success);
 assert(!owners.contains(8) && !channels.at(8));
 assert(bind(dormant,8)==NvResult::Success && owners.at(8)==43);
 dormant.OnClose(3);
 assert(owners.empty());
}
"""
compilers=list(dict.fromkeys(x for x in
    (shutil.which("clang++"),shutil.which("g++")) if x))
assert compilers, "C++20 compiler required"
with tempfile.TemporaryDirectory(prefix="encore-native-tsg-") as directory:
    tmp=Path(directory)
    for name,body in headers.items():
        dest=tmp/name
        dest.parent.mkdir(parents=True,exist_ok=True)
        dest.write_text(body)
    main=tmp/"tsg_real.cpp"
    main.write_text(fixture)
    for cc in compilers:
        for ps5 in (False,True):
            for opt in ("-O0","-O2"):
                exe=tmp/(Path(cc).name+"_"+str(int(ps5))+opt)
                cmd=[cc,"-std=c++20",opt,"-Wall","-Wextra","-Werror",
                     "-fsanitize=undefined","-fno-sanitize-recover=all",
                     "-I"+str(tmp),"-I"+str(src)]
                if ps5: cmd.append("-DPS5_NATIVE=1")
                cmd += [str(main),"-o",str(exe)]
                compiled=subprocess.run(cmd,capture_output=True,text=True,timeout=60)
                assert compiled.returncode==0,compiled.stderr[-6500:]
                run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=25)
                assert run.returncode==0,run.stderr[-6500:]
                print("NS2_NATIVE_TSG_LATE_BIND_PASS",Path(cc).name,opt,
                      "ps5_native="+str(int(ps5)),
                      "real_header=1 real_decoder=1 enabled_bind=1"
                      " failure_rollback=1 disabled_bind=1",flush=True)
