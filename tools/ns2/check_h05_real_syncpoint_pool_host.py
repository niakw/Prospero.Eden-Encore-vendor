#!/usr/bin/env python3
"""H05: execute the maintained NVDRV pool's safe atomic decoder reservation.

The NS2 method must never publish ID 0 or assert under exhaustion.
Four threads reserve 191 IDs exactly once. Both allocation APIs must skip
free IDs with outstanding renderer retirement leases.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[2]
OWNER=ROOT/"encore-active/eden/src/core/hle/service/nvdrv/core/syncpoint_manager.cpp"
HEADER=ROOT/"encore-active/eden/src/core/hle/service/nvdrv/core/syncpoint_manager.h"
source=OWNER.read_text()
start="u32 SyncpointManager::FindFreeSyncpoint() {"
end="\nvoid SyncpointManager::FreeSyncpoint("
assert source.count(start)==source.count(end)==1
real=start+source.split(start,1)[1].split(end,1)[0]
admission_start="bool SyncpointManager::IsSyncpointAllocated(u32 id) const {"
admission_end="\nbool SyncpointManager::HasSyncpointExpired("
assert source.count(admission_start)==source.count(admission_end)==1
admission=admission_start+source.split(admission_start,1)[1].split(admission_end,1)[0]
assert "std::scoped_lock lock{reservation_lock}" in admission
assert "mutable std::mutex reservation_lock;" in HEADER.read_text()
assert 'for (u32 id{1}; id < syncpoints.size(); ++id)' in real
assert real.index("std::lock_guard lock(reservation_lock)") < real.index("for (u32 id{1}")
assert 'return ReserveSyncpoint(id, client_managed)' in real
assert 'return 0;' in real
# Fail closed if upstream pins are ever mutated instead of using the overlay.
for rel in ("syncpoint_manager.h","syncpoint_manager.cpp"):
    assert "TryAllocateSyncpoint" not in (
        ROOT/"sources/eden/src/core/hle/service/nvdrv/core"/rel).read_text()
cmake=(ROOT/"encore-active/eden/native-hle-overrides.cmake").read_text()
assert "_encore_h05_header_root" in cmake and "_encore_h05_source" in cmake
assert "if(PS5_NATIVE)" in cmake
assert 'TryAllocateSyncpoint(bool client_managed)' in HEADER.read_text()
legacy=source.split("u32 SyncpointManager::AllocateSyncpoint(",1)[1].split(
    "\nu32 SyncpointManager::TryAllocateSyncpoint(",1)[0]
assert "return id != 0 ? ReserveSyncpoint(id, client_managed) : 0;" in legacy
host_header=(ROOT/"encore-active/eden/src/video_core/host1x/syncpoint_manager.h").read_text()
lease_start=host_header.index("    // Keep an ID unavailable to NVDRV")
lease_end=host_header.index("    u32 GetGuestSyncpointValue(",lease_start)
lease=host_header[lease_start:lease_end]
member_start=host_header.index("    std::shared_ptr<std::array<std::atomic<u32>, NUM_MAX_SYNCPOINTS>> gpu_retirement_counts")
member_end=host_header.index("    std::array<std::atomic<u32>, NUM_MAX_SYNCPOINTS> syncpoints_guest",member_start)
member=host_header[member_start:member_end]
assert real.count("HasPendingGpuRetirement(")==2

fixture=r"""
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <utility>
#include <mutex>
#include <thread>
#include <vector>
using u32=std::uint32_t;
#define ASSERT_MSG(x,...) ((void)(x))
namespace Tegra::Host1x {
class SyncpointManager {
public:
    static constexpr size_t NUM_MAX_SYNCPOINTS=192;
__LEASE__
__MEMBER__
    std::atomic<u32> completed{};
    void IncrementHost(u32){++completed;}
};
}
struct Host {Tegra::Host1x::SyncpointManager sync;auto& GetSyncpointManager(){return sync;}};
namespace Service::Nvidia::NvCore {
struct SyncpointManager {
    static constexpr std::size_t SyncpointCount = 192;
    struct Info{bool reserved{},client_managed{};};
    std::array<Info,192> syncpoints{};
    mutable std::mutex reservation_lock;
    Host host1x;
    u32 FindFreeSyncpoint();
    u32 AllocateSyncpoint(bool);
    u32 ReserveSyncpoint(u32 id,bool client_managed){
        assert(id>0 && id<syncpoints.size() && !syncpoints[id].reserved);
        syncpoints[id].reserved=true;
        syncpoints[id].client_managed=client_managed;
        return id;
    }
    u32 TryAllocateSyncpoint(bool client_managed);
    bool IsSyncpointAllocated(u32 id) const;
};
__REAL_OWNER__
__REAL_ADMISSION__
}
int main(){
    using Service::Nvidia::NvCore::SyncpointManager;
    SyncpointManager pool;
    std::array<std::atomic<unsigned>,192> obtained{};
    auto reserve=[&]{
        while(auto id=pool.TryAllocateSyncpoint(false)){
            assert(id>0 && id<obtained.size());
            assert(obtained[id].fetch_add(1)==0);
        }
    };
    std::thread a(reserve),b(reserve),c(reserve),d(reserve);
    a.join();b.join();c.join();d.join();
    unsigned total{};
    for(u32 id=1;id<192;++id){
        assert(pool.syncpoints[id].reserved && obtained[id]==1);
        ++total;
    }
    assert(total==191);
    for(u32 id=1;id<192;++id)assert(pool.IsSyncpointAllocated(id));
    assert(!pool.IsSyncpointAllocated(0) && !pool.IsSyncpointAllocated(192));
    assert(!pool.syncpoints[0].reserved && obtained[0]==0);
    assert(pool.TryAllocateSyncpoint(true)==0);
    assert(!pool.syncpoints[0].reserved);
    auto& syncpoint_manager=pool.host1x.sync;
    u32 value=77;
    std::function<void()> pending([&syncpoint_manager, value, lease = syncpoint_manager.CaptureGpuRetirement(value)] {
        (void)lease;
        syncpoint_manager.IncrementHost(value);
    });
    auto copied=pending;
    {
        std::scoped_lock lock{pool.reservation_lock};
        pool.syncpoints[77].reserved=false;
    }
    assert(!pool.IsSyncpointAllocated(77));
    assert(syncpoint_manager.HasPendingGpuRetirement(value));
    assert(pool.TryAllocateSyncpoint(true)==0);
    assert(pool.AllocateSyncpoint(true)==0);
    assert(!pool.syncpoints[0].reserved);
    copied=nullptr;
    assert(pool.TryAllocateSyncpoint(true)==0);
    std::thread consumer([&]{pending();pending=nullptr;});consumer.join();
    assert(syncpoint_manager.completed==1&&!syncpoint_manager.HasPendingGpuRetirement(value));
    assert(pool.TryAllocateSyncpoint(true)==77);
    assert(pool.syncpoints[77].client_managed);
    assert(pool.TryAllocateSyncpoint(true)==0);
    {
        auto pin=syncpoint_manager.CaptureGpuRetirement(value);
        auto moved=std::move(pin);
        std::scoped_lock lock{pool.reservation_lock};
        pool.syncpoints[77].reserved=false;
    }
    assert(syncpoint_manager.completed==1 && pool.AllocateSyncpoint(false)==77);
    {
        std::scoped_lock lock{pool.reservation_lock};
        pool.syncpoints[77].reserved=false;
    }
    {auto l1=syncpoint_manager.CaptureGpuRetirement(value);auto l2=l1;
     assert(pool.TryAllocateSyncpoint(false)==0);
     {auto l3=std::move(l2);assert(pool.TryAllocateSyncpoint(false)==0);}
     assert(pool.TryAllocateSyncpoint(false)==0);}
    assert(pool.AllocateSyncpoint(false)==77);
    assert(!syncpoint_manager.HasPendingGpuRetirement(192));
    std::function<void()> abandoned;
    {auto temporary=std::make_unique<Tegra::Host1x::SyncpointManager>();
     abandoned=[lease=temporary->CaptureGpuRetirement(1)]{(void)lease;};}
    abandoned=nullptr;
    std::puts("H05_REAL_SYNCPOINT_POOL_EXHAUSTION_PASS"
              " concurrent_unique=191 sentinel_zero=never_reserved"
              " exhausted=0 recycled=77 both_allocators_guard_retirement=1"
              " no_guest_fence_without_allocation=1");
}
""".replace("__REAL_OWNER__",real).replace("__REAL_ADMISSION__",admission).replace("__LEASE__",lease).replace("__MEMBER__",member)
compilers=list(dict.fromkeys(x for x in
    (shutil.which("clang++"),shutil.which("g++")) if x))
assert compilers
with tempfile.TemporaryDirectory(prefix="eden-h05-atomic-syncpoints-") as tmp:
    sourcefile=Path(tmp)/"pool.cpp"
    sourcefile.write_text(fixture)
    for cc in compilers:
        for opt in ("-O0","-O2"):
            exe=Path(tmp)/(Path(cc).name.replace("+","p")+opt)
            cmd=[cc,"-std=c++20",opt,"-Wall","-Wextra","-Werror",
                 "-fsanitize=undefined","-fno-sanitize-recover=all",
                 "-pthread",str(sourcefile),"-o",str(exe)]
            built=subprocess.run(cmd,capture_output=True,text=True,
                                 timeout=60,env=os.environ.copy())
            assert built.returncode==0,(cc,built.stderr[-5000:])
            ran=subprocess.run([str(exe)],capture_output=True,text=True,
                               timeout=20,env=os.environ.copy())
            assert ran.returncode==0,(cc,ran.stderr[-5000:])
            print(Path(cc).name,opt,ran.stdout.strip(),flush=True)
