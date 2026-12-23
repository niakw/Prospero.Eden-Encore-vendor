#!/usr/bin/env python3
"""Replay deferred first-use callback after actual pipeline destruction.

Compile exact source-selected PS5 QueueWork lambdas for BOTH Vulkan owners.
The GPU owner first completes the build, cache destroys the pipeline, and
only then the queued shader worker runs. An old callback using a stale this
reproduces ASan heap-use-after-free; selected leased callback must be safe.
NOT a console game test.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
src=root/"encore-active/eden/src/video_core/renderer_vulkan"
cases=[
    ("graphics","vk_graphics_pipeline_cost.cpp","vk_graphics_pipeline.h","worker_thread"),
    ("compute","vk_compute_pipeline_cost.cpp","vk_compute_pipeline.h","thread_worker")
]
def extract_queue(text,member):
    prefix=member+"->QueueWork([this, lease = build_queue_lifetime] {"
    assert text.count(prefix)==1, (member,text.count(prefix))
    i=text.index(prefix)
    j=text.index("            });",i)+len("            });")
    queue=text[i:j]
    assert queue.index("std::scoped_lock lock{lease->mutex};") < queue.index(
        "if (lease->destroyed) return;") < queue.index("RunBuild();")
    assert queue.count("RunBuild();")==1
    return queue

def source_verdict():
    queues={}
    for name,cost,header,worker in cases:
        cpp=(src/cost).read_text()
        hdr=(src/header).read_text()
        assert "struct BuildQueueLifetime {" in hdr
        assert "std::shared_ptr<BuildQueueLifetime> build_queue_lifetime" in hdr
        assert "bool destroyed{};" in hdr
        assert "std::mutex mutex;" in hdr
        assert "build_claimed.exchange(true, std::memory_order_acq_rel)" in cpp
        queues[name]=extract_queue(cpp,worker)
        # Publication, then lock-and-retire of the same captured lifetime.
        destructor="GraphicsPipeline::~GraphicsPipeline()" if name=="graphics" else (
            "ComputePipeline::~ComputePipeline()")
        assert cpp.count(destructor)==1
        tail=cpp[cpp.index(destructor):]
        assert tail.index("build_condvar.wait") < tail.index(
            "build_queue_lifetime->destroyed = true;")
        assert "std::scoped_lock lock{build_queue_lifetime->mutex};" in tail
    compute=(src/"vk_compute_pipeline.cpp").read_text()
    assert "ComputePipeline::~ComputePipeline()" in compute
    portable_destructor=compute.split("ComputePipeline::~ComputePipeline()",1)[1].split(
        "bool ComputePipeline::Configure",1)[0]
    assert "build_condvar.wait" in portable_destructor
    return queues

template=r"""
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
struct BuildQueueLifetime {
    std::mutex mutex;
    bool destroyed{};
};
struct Worker {
    std::function<void()> pending;
    template<class F> void QueueWork(F&& f) { pending=std::forward<F>(f); }
    void LateRun() {
        assert(pending);
        auto job=std::move(pending);
        pending={};
        job();
    }
};
class Pipeline {
public:
    std::shared_ptr<BuildQueueLifetime> build_queue_lifetime =
        std::make_shared<BuildQueueLifetime>();
    std::atomic_bool build_claimed{false};
    std::mutex build_mutex;
    std::condition_variable build_condvar;
    std::atomic_bool is_built{false};
    Worker* worker_thread{};
    Worker* thread_worker{};
    std::promise<void> started;
    std::promise<void> allow_finish;
    std::shared_future<void> unblock{allow_finish.get_future().share()};
    explicit Pipeline(Worker& worker) : worker_thread(&worker), thread_worker(&worker) {}
    void RunBuild() {
        // Model the selected source's atomic first-use claim. Accessing it
        // after Pipeline destruction MUST be reported by ASan.
        if (build_claimed.exchange(true,std::memory_order_acq_rel)) return;
        started.set_value();
        unblock.wait();
        {
            std::scoped_lock lock{build_mutex};
            is_built.store(true,std::memory_order_release);
        }
        build_condvar.notify_all();
    }
    void Queue() {
QUEUE
    }
    ~Pipeline() {
        if (!is_built.load(std::memory_order_acquire)) {
            std::unique_lock lock{build_mutex};
            build_condvar.wait(lock,[this] {
                return is_built.load(std::memory_order_acquire);
            });
        }
        {
            std::scoped_lock lock{build_queue_lifetime->mutex};
            build_queue_lifetime->destroyed = true;
        }
    }
};
int main() {
    Worker worker;
    auto* p=new Pipeline(worker);
    p->Queue();
    auto started=p->started.get_future();
    std::thread gpu([p] {p->RunBuild();});
    started.wait();
    p->allow_finish.set_value();
    gpu.join();
    // The queued shader worker has not run yet; this is now invalid.
    delete p;
    worker.LateRun();
    std::puts("VULKAN_LATE_QUEUE_AFTER_DESTRUCTION_SAFE");
}
"""

def execute(tmp,cc,name,body,legacy=False):
    source=tmp/(name+"-"+cc.replace("+","p")+("-old" if legacy else "-fixed")+".cpp")
    exe=source.with_suffix(".bin")
    source.write_text(template.replace("\nQUEUE\n","\n"+body+"\n"))
    subprocess.run([cc,"-std=c++20","-O1","-g0","-pthread",
                    "-Wall","-Wextra","-Werror",
                    "-fsanitize=address,undefined","-fno-sanitize-recover=all",
                    str(source),"-o",str(exe)],check=True,timeout=90)
    result=subprocess.run([str(exe)],capture_output=True,text=True,timeout=60,
        env={**os.environ,"ASAN_OPTIONS":"detect_leaks=0:abort_on_error=1"})
    if not legacy:
        if result.returncode or "VULKAN_LATE_QUEUE_AFTER_DESTRUCTION_SAFE" not in result.stdout:
            raise RuntimeError(f"{name}/{cc} selected callback unsafe: {result.returncode} "
                               +result.stderr[-2300:])
        print(cc,name,"LATE_WORKER_CALLBACK_SAFE")
    else:
        if result.returncode==0 or "heap-use-after-free" not in result.stderr:
            raise RuntimeError(f"{name}/{cc} old callback mutant was not detected: "
                               f"{result.returncode} "+result.stderr[-2200:])
        print(cc,name,"OLD_CALLBACK_ASAN_UAF_DETECTED")

queues=source_verdict()
with tempfile.TemporaryDirectory(prefix="vulkan-queued-lifetime-") as directory:
    tmp=Path(directory)
    for cc in ("g++","clang++"):
        if not shutil.which(cc):
            raise RuntimeError(f"required compiler not installed: {cc}")
        for name,_,_,_ in cases:
            execute(tmp,cc,name,queues[name])
            execute(tmp,cc,name,
                    "worker_thread->QueueWork([this] { RunBuild(); });",
                    legacy=True)
print("VULKAN_QUEUED_PIPELINE_LIFETIME_PASS graphics=1 compute=1 "
      "gcc=1 clang=1 legacy_ASAN_UAF=4")
