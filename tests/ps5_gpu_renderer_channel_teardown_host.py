#!/usr/bin/env python3
"""Real PS5-selected GPU destructor ordering source and ASan/UBSan host proof.

Eglantine #462 found renderer touching destroyed Maxwell channel flags.
Keep the G21 GPU worker stopped and renderer gone before channel destruction.
This is host lifecycle proof, not a PS5 console exit acceptance.
"""
from __future__ import annotations

from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OWNERS = {
    "vulkan": ROOT / "encore-active/eden/src/video_core/gpu_vulkan.cpp",
    "gl_native": ROOT / "encore-active/eden/src/video_core/gpu_gl_native.cpp",
    "gl_host": ROOT / "encore-active/eden/src/video_core/gpu_gl_host.cpp",
    "gl_native_dev": ROOT / "encore-active/eden/src/video_core/gpu_gl_native_dev.cpp",
    "gl_host_dev": ROOT / "encore-active/eden/src/video_core/gpu_gl_host_dev.cpp",
}
BASE = ROOT / "sources/eden/src/video_core/gpu.cpp"
historic=BASE.read_text()
assert "    ~Impl() = default;" in historic
assert historic.index("std::unique_ptr<VideoCore::RendererBase> renderer;") < historic.index(
    "::Common::unordered_map<s32, std::shared_ptr<Tegra::Control::ChannelState>> channels;")

mock = r"""
#include <cassert>
#include <memory>
#include <string>
#include <cstdio>
#include <cstdlib>
struct State {
    bool channels_alive=true, worker_running=true, notified=false;
    bool context_current=false, renderer_destroyed=false;
    unsigned stops=0, renderer_destroys=0, gl_finish=0, callbacks_retired=0, composites_cancelled=0;
};
static State state;
namespace Eden {
struct NativeRendererLifetime {
    static void RetireMappingCallbacks() {
        assert(!state.worker_running && state.channels_alive && state.notified);
        assert(!state.renderer_destroyed);
        ++state.callbacks_retired;
    }
};
}
namespace Settings { bool IsOpenGL() {return true;} }
[[maybe_unused]] static void glFinish(){
    assert(!state.worker_running);
    assert(state.context_current && state.channels_alive);
    ++state.gl_finish;
}
struct ThreadManager {
    void Stop() {state.worker_running=false;++state.stops;}
    ~ThreadManager(){Stop();}
};
struct Channel {
    ~Channel(){assert(state.renderer_destroyed);state.channels_alive=false;}
};
struct Renderer {
    struct GraphicsContext {
        void MakeCurrent(){state.context_current=true;}
    };
    GraphicsContext context;
    GraphicsContext& Context(){return context;}
    ~Renderer(){
       assert(state.channels_alive && !state.worker_running && state.notified);
       state.renderer_destroyed=true;
       ++state.renderer_destroys;
    }
};
struct Impl {
    void NotifyShutdown(){state.notified=true;}
    void CancelCompositeGuestActions(){
        assert(state.notified && !state.worker_running);
        ++state.composites_cancelled;
    }
    // This mirrors the exact dangerous C++ member declaration order
    // from gpu_vulkan.cpp: renderer before channels, worker last.
    std::unique_ptr<Renderer> renderer{std::make_unique<Renderer>()};
    std::unique_ptr<Channel> channels{std::make_unique<Channel>()};
    ThreadManager gpu_thread{};
__EXTRACTED_DESTRUCTOR__
};
int main(){
   { Impl impl; }
   assert(!state.channels_alive && state.renderer_destroyed);
   assert(!state.worker_running && state.notified);
   assert(state.renderer_destroys==1 && state.stops>=1);
__FINISH_ASSERT__
}
"""
compilers = [x for x in ("clang++","g++") if shutil.which(x)]
assert compilers, "C++20 compiler unavailable"
with tempfile.TemporaryDirectory(prefix="ps5-gpu-owner-shutdown-") as td:
    root=Path(td)
    for name,path in OWNERS.items():
        source=path.read_text()
        # Upstream Eglantine/Lichii include the complete dirty-manager type in gpu.cpp.
        # core/core.h only forward-declares it; iterating std::span<T> requires T complete
        # with the PS5 libc++ implementation used by the native build.
        dirty_include = '#include "core/gpu_dirty_memory_manager.h"'
        if "system.GetGPUDirtyMemoryManager()" in source:
            assert source.count(dirty_include) == 1, (
                name, "missing complete GPUDirtyMemoryManager include")
            assert source.index(dirty_include) < source.index(
                "system.GetGPUDirtyMemoryManager()"), name
        else:
            assert dirty_include not in source, (
                name, "complete-type include present without direct dirty-manager use")
        token="    ~Impl() {"
        assert source.count(token)==1
        begin=source.index(token)
        opening=source.index("{",begin)
        depth=0
        end=None
        for pos in range(opening,len(source)):
            if source[pos]=="{":
                depth+=1
            elif source[pos]=="}":
                depth-=1
                if depth==0:
                    end=pos+1
                    break
        assert end is not None, (name,"unclosed production GPU destructor")
        destructor=source[begin:end].strip()
        assert destructor.startswith("~Impl() {") and destructor.endswith("}")
        assert destructor.count("NotifyShutdown();")==1
        assert destructor.count("gpu_thread.Stop();")==1
        assert destructor.count("renderer.reset();")==1
        assert destructor.index("NotifyShutdown();") < destructor.index(
            "gpu_thread.Stop();") < destructor.index("renderer.reset();")
        assert source.index("std::unique_ptr<VideoCore::RendererBase> renderer;") < source.index(
            "::Common::unordered_map<s32, std::shared_ptr<Tegra::Control::ChannelState>> channels;")
        assert source.index("::Common::unordered_map<s32, std::shared_ptr<Tegra::Control::ChannelState>> channels;") < source.index(
            "VideoCommon::GPUThread::ThreadManager gpu_thread;")
        if name=="vulkan":
            assert "glFinish()" not in destructor
            gl_clause="assert(state.gl_finish==0);"
        else:
            assert destructor.index("renderer->Context().MakeCurrent();") < destructor.index(
                "glFinish();") < destructor.index("renderer.reset();")
            gl_clause="assert(state.gl_finish==1 && state.context_current);"
        test=mock.replace("__EXTRACTED_DESTRUCTOR__",destructor).replace(
            "__FINISH_ASSERT__",gl_clause)
        file=root/(name+".cpp");file.write_text(test)
        for compiler in compilers:
            exe=root/(name+"-"+compiler.replace("+","p"))
            proc=subprocess.run([compiler,"-std=c++20","-O1","-Wall","-Wextra",
                                 "-Werror","-fsanitize=address,undefined",
                                 "-fno-sanitize-recover=all",str(file),"-o",str(exe)],
                                 capture_output=True,text=True,timeout=60)
            assert proc.returncode==0,(name,compiler,proc.stderr[-4000:])
            proc=subprocess.run([str(exe)],capture_output=True,text=True,timeout=30)
            assert proc.returncode==0,(name,compiler,proc.stderr[-2000:])
print("PS5_GPU_SHUTDOWN_RENDERER_BEFORE_CHANNELS_HOST_PASS "
      "real_selected_g21_owners=5 GPU_worker_stopped=1 "
      "OpenGL_context_preserved=1 channel_uaf_order=prevented "
      "console_exit=unverified")


# Real selected PS5 G21 retirement path: compile the SAME production method,
# not a rewritten translation. The fake GPU worker/fence owner is limited to
# testing receipt publication and refusal, not backend or console GPU timing.
gpu_native = OWNERS["gl_native"].read_text()
gpu_vk = OWNERS["vulkan"].read_text()
def retire_method(source):
    token = "    bool TryRetireNativeMappings() {"
    assert source.count(token) == 1
    begin = source.index(token)
    opening = source.index("{", begin)
    depth = 0
    for pos in range(opening, len(source)):
        if source[pos] == "{":
            depth += 1
        elif source[pos] == "}":
            depth -= 1
            if depth == 0:
                return source[begin:pos + 1]
    raise AssertionError("unbalanced production GPU retirement method")

retire = retire_method(gpu_native)
assert retire == retire_method(gpu_vk), "native G21 must share Vulkan's real retirement receipt"
assert "return impl->TryRetireNativeMappings();" in gpu_native
assert retire.index("VideoCommon::GPUThread::IsWorkerThread()") < retire.index(
    "RetireChannelAtBoundary(") < retire.index("ReleaseFences(true)")
assert "scheduler.HasPendingNativeChannels()" in retire
assert "retired->store(true, std::memory_order_release);" in retire
assert "retired->load(std::memory_order_acquire)" in retire

retirement_cpp = r"""
#include <atomic>
#include <cassert>
#include <functional>
#include <memory>
#include <stdexcept>
namespace VideoCommon { namespace GPUThread {
    bool worker_thread{};
    bool IsWorkerThread() { return worker_thread; }
}}
struct Rasterizer {
    unsigned fences{};
    bool throw_fence{};
    void ReleaseFences(bool force) {
        assert(force);
        ++fences;
        if (throw_fence) throw std::runtime_error("fence rejected");
    }
};
struct Renderer {
    Rasterizer rasterizer;
    Rasterizer* ReadRasterizer() { return &rasterizer; }
};
struct Scheduler {
    bool pending{};
    bool HasPendingNativeChannels() const { return pending; }
};
struct ThreadManager {
    bool abandoned{}, shutdown_before_callback{};
    unsigned queued{};
    std::atomic_bool* shutdown{};
    void RetireChannelAtBoundary(std::function<void()> action, bool async) {
        assert(async);
        ++queued;
        if (abandoned) return;  // stopped queue: no retirement receipt
        if (shutdown_before_callback) shutdown->store(true);
        action();
    }
};
struct Impl {
    std::atomic_bool shutting_down{};
    Renderer owned_renderer{};
    Renderer* renderer{&owned_renderer};
    Scheduler scheduler{};
    ThreadManager gpu_thread{};
    bool is_async{true};
    Impl() { gpu_thread.shutdown = &shutting_down; }
__PRODUCTION_RETIREMENT__
};
int main() {
    {
        Impl p;
        assert(p.TryRetireNativeMappings());
        assert(p.gpu_thread.queued == 1 && p.owned_renderer.rasterizer.fences == 1);
    }
    {
        Impl p; p.scheduler.pending = true;
        assert(!p.TryRetireNativeMappings());
        assert(p.gpu_thread.queued == 1 && p.owned_renderer.rasterizer.fences == 0);
    }
    {
        Impl p; VideoCommon::GPUThread::worker_thread = true;
        assert(!p.TryRetireNativeMappings());
        assert(p.gpu_thread.queued == 0);
        VideoCommon::GPUThread::worker_thread = false;
    }
    {
        Impl p; p.shutting_down.store(true);
        assert(!p.TryRetireNativeMappings());
        assert(p.gpu_thread.queued == 0);
    }
    {
        Impl p; p.gpu_thread.abandoned = true;
        assert(!p.TryRetireNativeMappings());
        assert(p.owned_renderer.rasterizer.fences == 0);
    }
    {
        Impl p; p.gpu_thread.shutdown_before_callback = true;
        assert(!p.TryRetireNativeMappings());
        assert(p.owned_renderer.rasterizer.fences == 0);
    }
    {
        Impl p; p.owned_renderer.rasterizer.throw_fence = true;
        bool rejected = false;
        try { (void)p.TryRetireNativeMappings(); }
        catch (const std::runtime_error&) { rejected = true; }
        assert(rejected); // never forge an acknowledged GPU fence on failure
    }
}
""".replace("__PRODUCTION_RETIREMENT__", retire)
with tempfile.TemporaryDirectory(prefix="ps5-native-memory-retire-") as td:
    source = Path(td)/"retire.cpp"
    source.write_text(retirement_cpp)
    for compiler in compilers:
        exe = Path(td)/("retire-" + compiler.replace("+", "p"))
        proc = subprocess.run(
            [compiler, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror",
             "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
             str(source), "-o", str(exe)], capture_output=True, text=True, timeout=60)
        assert proc.returncode == 0, (compiler, proc.stderr[-4000:])
        proc = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
        assert proc.returncode == 0, (compiler, proc.stderr[-4000:])
print("PS5_NATIVE_GPU_RETIRE_RECEIPT_HOST_PASS actual_G21_CPP=1 "
      "success=1 pending_channel_refused=1 worker_recursion_refused=1 "
      "shutdown_refused=1 abandoned_work_refused=1 backend_exception_refused=1 "
      "PS5_console=unverified")
