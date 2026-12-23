#!/usr/bin/env python3
"""C++ host test of the selected GSV-102 asynchronous IPC and retirement owner.

The selected functions are extracted verbatim. ReleaseMemory is replaced by a
deterministic pin/fence stub: this qualifies request scheduling and event timing,
not PS5 NVMap, GMMU, GPU fences or console gameplay.
"""
from pathlib import Path
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
src=(root/"encore-active/eden/src/core/hle/service/am/service/gpu_worker.cpp").read_text()
hdr=(root/"encore-active/eden/src/core/hle/service/am/service/gpu_worker.h").read_text()
def method(sig):
    assert src.count(sig)==1, sig
    return sig+src.split(sig,1)[1].split("\n}\n",1)[0]+"\n}\n"

queue=method("Result IGpuWorker::QueueDeferredRelease(u32 id, u32 notification) {")
runner=method("void IGpuWorker::ProcessDeferredReleases(std::stop_token stop) {")
handler=method("void IGpuWorker::DestroyGpuAccessibleMemory(HLERequestContext& ctx) {")
shutdown=src.split("IGpuWorker::~IGpuWorker() {",1)[1].split(
    "    // Drain guest GPU work",1)[0]
for token in (
    "m_release_thread.request_stop();",
    "m_release_cv.notify_all();",
    "m_release_thread.join();",
    "m_quarantined_nv_session = true;",
):
    assert token in shutdown,token
for token in (
    "std::condition_variable m_release_cv;",
    "std::map<u32, u32> m_deferred_releases;",
    "std::jthread m_release_thread;",
    "u32 m_last_deferred_release_id{};",
):
    assert token in hdr,token
assert runner.index("result = ReleaseMemory(") < runner.index("m_deferred_releases.erase(id)")
assert "std::scoped_lock lock{m_mutex, m_shared->mutex};" in runner
assert "if (m_deferred_releases.contains(release->id))" in handler
assert "m_release_cv.wait_for(" in runner

# Source-extracted admission policy: once 102 is accepted, other GSV
# operations must never create a fresh 211/216 pin on its handle. Existing
# 213/215 unmap and worker-retirement operations remain callable.
map211=src.split("void IGpuWorker::NormalMapGpuMemory4K(",1)[1].split(
    "void IGpuWorker::NormalModifyGpuMemory4K(",1)[0]
map216=src.split("void IGpuWorker::ExecuteSparseMapRequests(",1)[1].split(
    "Result IGpuWorker::RegisterMemory(",1)[0]
guard211="!m_deferred_releases.contains(request->memory)"
guard216="""if (m_deferred_releases.contains(range->handle)) {
                                result = Kernel::ResultBusy;
                                break;
                            }"""
assert map211.count(guard211)==1
assert map211.index(guard211)<map211.index("as->MapNative4K(")
assert map216.count(guard216)==1
assert map216.index(guard216)<map216.index("staged.push_back(staged_entry)")
assert "m_deferred_releases" not in src.split(
    "void IGpuWorker::NormalUnmapGpuMemory4K(",1)[1].split(
    "void IGpuWorker::CreateSparseRegion(",1)[0]

assert "m_deferred_releases.upper_bound(m_last_deferred_release_id)" in runner

cpp=r"""
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
using u32=std::uint32_t;
struct Result {
    u32 raw{};
    bool IsSuccess() const {return raw==0;}
};
constexpr Result ResultSuccess{};
namespace Kernel {
constexpr Result ResultBusy{0xf401};
constexpr Result ResultOutOfResource{0xf402};
constexpr Result ResultInvalidCombination{0xf403};
constexpr Result ResultInvalidState{0xf404};
}
struct Shared {std::mutex mutex;};
struct System {
    std::atomic<bool> powered{true}, shutting_down{false};
    bool IsPoweredOn() const {return powered.load();}
    bool IsShuttingDown() const {return shutting_down.load();}
};
struct HLERequestContext {
    u32 words[4]{};
    u32 reply{~0u};
    const u32* CommandBuffer()const{return words;}
    unsigned GetCommand()const{return 102;}
};
struct MemoryReleaseRequest {u32 id,notification;};
std::optional<MemoryReleaseRequest> DecodeGpuMemoryRelease(const std::array<u32,4>& request){
    if(request[0]!=102 || !request[2] || request[3]>=16)return {};
    return MemoryReleaseRequest{request[2],request[3]};
}
static void TraceNs2WorkerResult(unsigned,u32){}
namespace IPC {
struct ResponseBuilder {
    HLERequestContext& ctx;
    ResponseBuilder(HLERequestContext& c,int):ctx(c){}
    void Push(u32 value){ctx.reply=value;}
};
}
#define LOG_ERROR(...) do {} while(false)
class IGpuWorker {
public:
    System system;
    std::mutex m_mutex;
    std::condition_variable m_release_cv;
    std::map<u32,u32> m_deferred_releases;
    u32 m_last_deferred_release_id{};
    std::jthread m_release_thread;
    std::shared_ptr<Shared> m_shared=std::make_shared<Shared>();
    bool m_quarantined_nv_session{};
    std::atomic<bool> ready{false};
    std::atomic<bool> ready_eight{false};
    std::atomic<bool> fail_after_ready{false};
    std::atomic<int> signals{0}, freed{0}, attempts{0}, last_freed_id{0};
    bool CanMap211(u32 memory) {
        struct { u32 memory; } request_owner{memory};
        auto* request=&request_owner;
        return __GSV211_ADMISSION__;
    }
    Result TryMap216(u32 handle) {
        struct { u32 handle; } range_owner{handle};
        auto* range=&range_owner;
        Result result=ResultSuccess;
        for(int i=0;i<1;++i) {
__GSV216_GUARD__
        }
        return result;
    }
    Result ReleaseMemory(u32 id,u32) {
        ++attempts;
        if(!(id==8 ? ready_eight.load() : ready.load())) return Kernel::ResultBusy;
        if(fail_after_ready.load()) return Kernel::ResultInvalidState;
        last_freed_id.store(id);
        ++freed;++signals;return ResultSuccess;
    }
    Result QueueDeferredRelease(u32,u32);
    void ProcessDeferredReleases(std::stop_token);
    void DestroyGpuAccessibleMemory(HLERequestContext&);
    void Close(){
""" + shutdown + r"""
    }
    ~IGpuWorker(){Close();}
};
""" + queue + runner + handler + r"""
static HLERequestContext req(u32 id=7,u32 event=3){
    HLERequestContext c;
    c.words[0]=102;c.words[2]=id;c.words[3]=event;
    return c;
}
static void wait_for_signal(IGpuWorker& w){
    for(int count=0;count<250 && w.signals.load()==0;++count)
        std::this_thread::sleep_for(std::chrono::milliseconds{4});
    assert(w.signals.load()==1);
}
int main(){
    { IGpuWorker w;
      auto c=req();w.DestroyGpuAccessibleMemory(c);
      assert(c.reply==0 && w.signals.load()==0 && w.freed.load()==0);
      assert(!w.CanMap211(7));
      assert(w.CanMap211(8));
      assert(w.TryMap216(7).raw==Kernel::ResultBusy.raw);
      assert(w.TryMap216(8).IsSuccess());
      auto second=req();w.DestroyGpuAccessibleMemory(second);
      assert(second.reply==Kernel::ResultBusy.raw && w.freed.load()==0);
      std::this_thread::sleep_for(std::chrono::milliseconds{15});
      assert(w.signals.load()==0 && w.freed.load()==0);
      w.ready.store(true);
      wait_for_signal(w);
      {std::scoped_lock lock{w.m_mutex};assert(w.m_deferred_releases.empty());}
      assert(w.freed.load()==1);
      assert(w.CanMap211(7));
      assert(w.TryMap216(7).IsSuccess());
    }
    // Independent pending releases must not be starved by the first
    // permanently pinned handle, or a later event will never fire.
    { IGpuWorker w;
      auto first=req(7,3),second=req(8,4);
      w.DestroyGpuAccessibleMemory(first);
      w.DestroyGpuAccessibleMemory(second);
      assert(first.reply==0 && second.reply==0);
      w.ready_eight.store(true);
      wait_for_signal(w);
      assert(w.last_freed_id.load()==8 && w.freed.load()==1);
      w.Close();
      assert(w.m_quarantined_nv_session);
    }
    { IGpuWorker w;w.ready.store(true);
      auto c=req();w.DestroyGpuAccessibleMemory(c);
      assert(c.reply==0 && w.signals.load()==1 && w.freed.load()==1);
      assert(!w.m_release_thread.joinable());
    }
    { IGpuWorker w;auto c=req();w.DestroyGpuAccessibleMemory(c);
      assert(c.reply==0 && w.signals.load()==0);
      w.Close();
      assert(w.m_quarantined_nv_session && w.signals.load()==0 &&
             w.freed.load()==0);
    }
    { IGpuWorker w;auto c=req();w.DestroyGpuAccessibleMemory(c);
      w.fail_after_ready.store(true);w.ready.store(true);
      for(int count=0;count<250 && !w.m_quarantined_nv_session;++count)
          std::this_thread::sleep_for(std::chrono::milliseconds{4});
      w.Close();
      assert(w.m_quarantined_nv_session && w.signals.load()==0 &&
             w.freed.load()==0);
    }
    std::puts("NS2_GSV102_ASYNC_SELECTED_CPP_PASS ack=1 delayed_event=1 round_robin=1 211_216_admission=1 double_free=0 shutdown_quarantine=1");
}
"""
# Replace both source-extracted mapping guards in the COMPLETE harness,
# including its class definition. Previously the replacement touched only
# the tail literal after the class and left undeclared placeholders.
assert cpp.count("__GSV211_ADMISSION__")==1
assert cpp.count("__GSV216_GUARD__")==1
cpp=cpp.replace("__GSV211_ADMISSION__",guard211).replace(
    "__GSV216_GUARD__",guard216)
assert "__GSV" not in cpp

# No unsafe polling of the non-atomic quarantine flag in the source-extracted
# test. The cancellation checks read that state only after joining.
cpp=cpp.replace(
    "for(int count=0;count<250 && !w.m_quarantined_nv_session;++count)",
    "for(int count=0;count<20;++count)")
with tempfile.TemporaryDirectory(prefix="encore-gsv-102-") as directory:
    main=Path(directory)/"gsv102.cpp"
    main.write_text(cpp)
    for cc in ("g++","clang++"):
        exe=Path(directory)/(cc+"-gsv102")
        subprocess.run(
            [cc,"-std=c++20","-O1","-g0","-pthread","-Wall","-Wextra","-Werror",
             "-fsanitize=undefined","-fno-sanitize-recover=all",
             str(main),"-o",str(exe)],check=True,timeout=80)
        run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=40)
        if run.returncode or "NS2_GSV102_ASYNC_SELECTED_CPP_PASS" not in run.stdout:
            raise RuntimeError(f"{cc}: selected owner failed"
                               f"\n{run.stdout[-3000:]}\n{run.stderr[-3000:]}")
        print(cc,run.stdout.strip())
    # Mutation back to the synchronous Busy response must fail the SAME test.
    old=cpp.replace(
        "result = QueueDeferredRelease(release->id, release->notification);",
        "result = Kernel::ResultBusy; /* legacy synchronous GSV Busy response */")
    assert old!=cpp
    old_src=Path(directory)/"old.cpp"
    old_src.write_text(old)
    exe=Path(directory)/"old"
    subprocess.run(["g++","-std=c++20","-O0","-pthread",str(old_src),
                    "-o",str(exe)],check=True,timeout=80)
    legacy=subprocess.run([str(exe)],capture_output=True,text=True,timeout=30)
    assert legacy.returncode!=0, "Synchronous Busy mutant unexpectedly passed"
    print("NS2_GSV102_SYNCHRONOUS_BUSY_MUTANT_DETECTED")
