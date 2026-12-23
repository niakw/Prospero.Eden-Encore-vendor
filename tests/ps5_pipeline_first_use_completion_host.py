#!/usr/bin/env python3
"""Source-extracted graphics+compute first-use backlog handoff regression.

The Vulkan GPU worker may steal a queued RunBuild. The original QueueWork
wrapper then returned and decremented pending_first_use_* while a live
vkCreate*Pipelines was still running. Compile actual selected RunBuild,
queue and completion RAII guard, plus an intentionally broken old mutant.
Synthetic worker scheduling is not native PS5 frame-time proof.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
src=root/"encore-active/eden/src/video_core/renderer_vulkan"
cases=[
    ("graphics","GraphicsPipeline","worker_thread",
     "pending_first_use_graphics_builds","vk_graphics_pipeline_cost.cpp",
     "fast_first_runtime"),
    ("compute","ComputePipeline","thread_worker",
     "pending_first_use_compute_builds","vk_compute_pipeline_cost.cpp",
     "counted_first_use")
]

prefix=r"""
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

struct ExitFactory {
    template<typename F>
    struct Guard {
        F callback;
        ~Guard() { callback(); }
    };
    template<typename F>
    auto operator+(F&& f) const {
        return Guard<std::decay_t<F>>{std::forward<F>(f)};
    }
};
#define JOIN2(a,b) a##b
#define JOIN(a,b) JOIN2(a,b)
#define SCOPE_EXIT auto JOIN(scope_exit_,__LINE__) = ExitFactory{} + [&]()

struct BuildQueueLifetime {
    std::mutex mutex;
    bool destroyed{};
};
struct FakeWorker {
    std::function<void()> pending;
    bool reject{};
    template<typename F> void QueueWork(F&& callback) {
        if(reject) throw std::runtime_error("queue rejected");
        assert(!pending);
        pending=std::forward<F>(callback);
    }
    void RunQueued() {
        assert(pending);
        auto callback=std::move(pending);
        pending=nullptr;
        callback();
    }
};
struct Scenario {
    std::promise<void> started;
    std::promise<void> released;
    std::shared_future<void> release{released.get_future().share()};
    void Execute() {
        started.set_value();
        release.wait();
    }
};
namespace Vulkan {
std::atomic<unsigned> pending_first_use_graphics_builds{0};
std::atomic<unsigned> pending_first_use_compute_builds{0};
}
using namespace Vulkan;
"""
postfix=r"""
template<typename Pipeline>
void CheckSteal(const char* label, std::atomic<unsigned>& counter) {
    assert(counter.load()==0);
    FakeWorker worker{};
    Scenario scene{};
    Pipeline p{};
    p.Install(&worker,scene);
    p.QueueFirstUse();
    if(counter.load()!=1) { std::fprintf(stderr,"%s missing queued count\n",label);std::exit(2); }
    auto started=scene.started.get_future();
    std::thread gpu([&] {p.RunBuild();});
    started.wait(); // The GPU worker stole the slow real pipeline.
    worker.RunQueued(); // Shader worker finds build_claimed=true and returns.
    const unsigned during=counter.load(std::memory_order_acquire);
    scene.released.set_value();
    gpu.join();
    if(during!=1 || counter.load()!=0) {
        std::fprintf(stderr,"%s PREMATURE_FIRST_USE_RELEASE during=%u after=%u\n",
                     label,during,counter.load());
        std::exit(13);
    }
    std::printf("%s GPU_STEAL_STAYS_COUNTED\n",label);
}
template<typename Pipeline>
void CheckWorkerFirst(const char* label,std::atomic<unsigned>& counter) {
    assert(counter.load()==0);
    FakeWorker worker{};
    Scenario scene{};
    Pipeline p{};
    p.Install(&worker,scene);
    p.QueueFirstUse();
    auto started=scene.started.get_future();
    std::thread builder([&] { worker.RunQueued(); });
    started.wait(); // The shader worker owns the build.
    p.RunBuild(); // GPU finds claimed and cannot release the queue receipt.
    const unsigned during=counter.load(std::memory_order_acquire);
    scene.released.set_value();
    builder.join();
    if(during!=1 || counter.load()!=0) {
        std::fprintf(stderr,"%s WORKER_STEAL_COUNT_ERROR\n",label);
        std::exit(14);
    }
    std::printf("%s BUILDER_FIRST_STAYS_COUNTED\n",label);
}
template<typename Pipeline>
void CheckQueueRejected(const char* label,std::atomic<unsigned>& counter) {
    assert(counter.load()==0);
    FakeWorker worker{}; worker.reject=true;
    Scenario unused{};
    Pipeline p{};
    p.Install(&worker,unused);
    bool threw=false;
    try{p.QueueFirstUse();}catch(const std::runtime_error&){threw=true;}
    if(!threw||counter.load()!=0){
        std::fprintf(stderr,"%s QUEUE_REJECTION_LEAK\n",label);std::exit(15);
    }
    std::printf("%s QUEUE_REJECTION_COMPENSATED\n",label);
}
template<typename Pipeline>
void CheckInline(const char* label,std::atomic<unsigned>& counter) {
    assert(counter.load()==0);
    Scenario scene{};
    Pipeline p{};
    p.Install(nullptr,scene);
    auto started=scene.started.get_future();
    std::thread t([&] {p.RunBuild();});
    started.wait();
    if(counter.load()!=0) {
        std::fprintf(stderr,"%s INLINE_COUNT_INFLATION\n",label);std::exit(16);
    }
    scene.released.set_value();
    t.join();
    if(counter.load()!=0) {
        std::fprintf(stderr,"%s INLINE_COUNT_LEAK\n",label);std::exit(17);
    }
    std::printf("%s INLINE_UNCOUNTED\n",label);
}
int main() {
    CheckSteal<GraphicsPipeline>("graphics",pending_first_use_graphics_builds);
    CheckSteal<ComputePipeline>("compute",pending_first_use_compute_builds);
    CheckWorkerFirst<GraphicsPipeline>("graphics",pending_first_use_graphics_builds);
    CheckWorkerFirst<ComputePipeline>("compute",pending_first_use_compute_builds);
    CheckQueueRejected<GraphicsPipeline>("graphics",pending_first_use_graphics_builds);
    CheckQueueRejected<ComputePipeline>("compute",pending_first_use_compute_builds);
    CheckInline<GraphicsPipeline>("graphics",pending_first_use_graphics_builds);
    CheckInline<ComputePipeline>("compute",pending_first_use_compute_builds);
    std::puts("VULKAN_FIRST_USE_SELECTED_OWNERS_PASS graphics=1 compute=1 "
              "steal=2 builder_first=2 queue_fail=2 inline=2");
}
"""

def exact_region(content,needle,end):
    assert content.count(needle)==1,(needle,content.count(needle))
    start=content.index(needle)
    end_index=content.find(end,start)
    assert end_index>=0,(needle,end)
    return content[start:end_index]

def source_parts(owner,class_name,pointer,counter,flag):
    source=(src/owner).read_text()
    start="void "+class_name+"::RunBuild() {"
    run=exact_region(source,start,"\n}\n")+"\n}"
    # Extract the selected *real* queued receipt, including failure refund.
    queued=exact_region(source,
        counter+".fetch_add(1, std::memory_order_release);",
        "\n#else")
    assert queued.count(counter+".fetch_sub(1, std::memory_order_release);")==1
    assert queued.count(pointer+"->QueueWork([this, lease = build_queue_lifetime] {")==1
    assert "if (lease->destroyed) return;" in queued
    # Bind the actual RAII from the REAL lambda, not a test-model replacement.
    func=exact_region(source,"    auto func{[this,","\n    build_task = std::move(func);")
    first=func.index("        SCOPE_EXIT {")
    end=func.index("        };",first)+len("        };")
    guard=func[first:end]
    assert guard.count(counter+".fetch_sub(1, std::memory_order_release);")==1
    assert "if ("+flag+")" in guard
    # A forgotten inner worker guard would accidentally double-decrement.
    assert source.count(counter+".fetch_sub(1, std::memory_order_release);")==2
    assert "build_claimed.exchange(true, std::memory_order_acq_rel)" in run
    assert "build_task = nullptr;" in run
    assert "auto task = std::move(build_task);" in run
    return run,queued,guard

def build_source(legacy=False):
    sections=[prefix]
    for name,class_name,pointer,counter,owner,flag in cases:
        run,queued,guard=source_parts(owner,class_name,pointer,counter,flag)
        if legacy:
            # Mutant reproduces the old early release when the GPU steals
            # RunBuild(). No RAII on the actual task; only the queued ticket.
            guard="            (void)"+flag+";"  # Preserve capture without RAII.
            # Keep the new lifetime lease but move the old counter decrement
            # back onto the queued ticket: this must expose the same race.
            assert queued.count("                RunBuild();")==1
            queued=queued.replace(
                "                RunBuild();",
                "                SCOPE_EXIT { "+counter+
                ".fetch_sub(1, std::memory_order_release); };\n"+
                "                RunBuild();")
            # Catch refund remains unchanged.
        sections.append(f"""
class {class_name} {{
public:
    std::atomic<bool> build_claimed{{false}};
    std::function<void()> build_task;
    bool build_handed_off{{}};
    std::shared_ptr<BuildQueueLifetime> build_queue_lifetime =
        std::make_shared<BuildQueueLifetime>();
    FakeWorker* {pointer}{{}};
    void RunBuild();
    void Install(FakeWorker* worker, Scenario& scene) {{
        {pointer}=worker;
        const bool {flag}=worker!=nullptr;
        build_task=[{flag}, &scene] {{
{guard}
            scene.Execute();
        }};
    }}
    void QueueFirstUse() {{
{queued}
    }}
}};
{run}
""")
    sections.append(postfix)
    return "\n".join(sections)

with tempfile.TemporaryDirectory(prefix="vulkan-build-owner-") as work:
    tmp=Path(work)
    selected=build_source()
    mutant=build_source(legacy=True)
    for cc in ("g++","clang++"):
        if not shutil.which(cc):
            raise RuntimeError(f"required compiler missing: {cc}")
        for label,source in (("current",selected),("old-mutant",mutant)):
            path=tmp/(label+"-"+cc.replace("+","p")+".cpp")
            binary=path.with_suffix(".bin")
            path.write_text(source)
            subprocess.run([cc,"-std=c++20","-O1","-g0","-pthread",
                            "-Wall","-Wextra","-Werror",
                            "-fsanitize=undefined","-fno-sanitize-recover=all",
                            str(path),"-o",str(binary)],check=True,timeout=90)
            result=subprocess.run([str(binary)],capture_output=True,text=True,timeout=60)
            if label=="current":
                if result.returncode or "VULKAN_FIRST_USE_SELECTED_OWNERS_PASS" not in result.stdout:
                    raise RuntimeError(f"{cc} actual owner FAILED: {result.returncode} "
                                       +result.stderr[-3000:])
                print(cc,result.stdout.strip())
            elif result.returncode!=13 or "graphics PREMATURE_FIRST_USE_RELEASE" not in result.stderr:
                raise RuntimeError(f"{cc} legacy mutant FAILED to expose the bug: "
                                   f"rc={result.returncode} {result.stderr[-3000:]}")
            else:
                print(cc,"LEGACY_QUEUE_TICKET_EARLY_RELEASE_DETECTED")
# Compile the EXACT selected ComputePipeline closure capture in BOTH the
# native and desktop preprocessor modes. A native-only count flag must never
# produce -Wunused-lambda-capture (or alter the desktop closure).
compute_source=(src/"vk_compute_pipeline_cost.cpp").read_text()
capture_start="    auto func{[this, shader_notify, pipeline_statistics"
assert compute_source.count(capture_start)==1
cap_start=compute_source.index(capture_start)
cap_end=compute_source.index("               ] {",cap_start)+len("               ] {")
capture=compute_source[cap_start:cap_end]
assert "#ifdef PS5_NATIVE\n               , counted_first_use = (thread_worker != nullptr)\n#endif" in capture
desktop_probe=r"""
class ComputeCaptureProbe {
public:
    void* thread_worker{};
    void Execute() {
        auto* shader_notify=this;
        auto* pipeline_statistics=this;
"""+capture+r"""
            (void)this;
            (void)shader_notify;
            (void)pipeline_statistics;
#ifdef PS5_NATIVE
            (void)counted_first_use;
#endif
        }};
        func();
    }
};
int main() {
    ComputeCaptureProbe probe;
    probe.Execute();
}
"""
with tempfile.TemporaryDirectory(prefix="compute-capture-parity-") as work:
    tmp=Path(work)
    for cc in ("g++","clang++"):
        for native in (False,True):
            source=tmp/(cc.replace("+","p")+("-native" if native else "-desktop")+".cpp")
            binary=source.with_suffix(".bin")
            source.write_text(desktop_probe)
            args=[cc,"-std=c++20","-O1","-g0","-Wall","-Wextra","-Werror"]
            if cc=="clang++":
                args+=["-Wunused-lambda-capture"]
            if native:
                args+=["-DPS5_NATIVE"]
            subprocess.run([*args,str(source),"-o",str(binary)],check=True,timeout=60)
            subprocess.run([str(binary)],check=True,timeout=10)
            print(cc,"NATIVE_CAPTURE_PASS" if native else "DESKTOP_CAPTURE_PASS")

print("VULKAN_FIRST_USE_SELECTED_OWNERS_PASS gcc=1 clang=1 legacy_mutant=2 desktop_capture=2 native_capture=2")
