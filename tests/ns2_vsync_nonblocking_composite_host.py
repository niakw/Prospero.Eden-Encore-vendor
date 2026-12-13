#!/usr/bin/env python3
"""P0 VSync liveness: extract and compile the GPU owner C++ under sanitizers."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
owners = ['encore-active/eden/src/video_core/gpu.cpp','encore-active/eden/src/video_core/gpu_vulkan.cpp','encore-active/eden/src/video_core/gpu_gl_host.cpp','encore-active/eden/src/video_core/gpu_gl_host_dev.cpp','encore-active/eden/src/video_core/gpu_gl_native.cpp','encore-active/eden/src/video_core/gpu_gl_native_dev.cpp']
methods = []
for name in owners:
    source = (root / name).read_text()
    begin = source.index('    bool TryWaitForComposite() {')
    end = source.index('    void WaitForComposite() {', begin)
    method = source[begin:end]
    assert 'CurrentSyncRequestFence() < fence' in method
    assert method.index('CurrentSyncRequestFence() < fence') < method.index('WaitForSyncOperation(fence)')
    assert method.index('WaitForSyncOperation(fence)') < method.rindex('pending_composite_fence = 0;')
    methods.append(method)
# The Vulkan owner has a stricter completion contract: registering a
# Host1x callback is not the same as submitting the actual Vulkan composite.
assert len(set(methods[i] for i in (0, 2, 3, 5))) == 1, (
    'Legacy/GL GPU C++ owner admission contract drift')
# Native PS5 now has the same two independent completion requirements as
# portable Vulkan: Host1x callback actually executed, then GPU blit retired.
assert methods[4] != methods[0]
for index in (1, 4):
    assert 'pending_composite_completion->load(std::memory_order_acquire)' in methods[index]
    assert 'renderer->IsCompositeGpuComplete()' in methods[index]
    assert methods[index].index('pending_composite_completion->load(') < (
        methods[index].index('renderer->IsCompositeGpuComplete()')) < (
        methods[index].rindex('pending_composite_fence = 0;'))
native_source = (root / owners[4]).read_text()
# The Host1x signaling thread must only hand off. Completion is
# published exactly once after the selected GPU owner composites.
assert native_source.count('submitted->store(true, std::memory_order_release);') == 1
assert 'due_composites.Reached(' in native_source
assert 'VideoCommon::GPUThread::IsWorkerThread()' in native_source
assert 'gpu_thread.TickGPU(true);' in native_source
assert 'renderer->Composite(composite_layers);' not in native_source
assert 'CompositeOnOwner(composite_layers, submitted);' in native_source
assert 'sync.DeregisterGuestAction(action.syncpoint, action.handle);' in native_source
assert 'CancelCompositeGuestActions();' in native_source
assert native_source.index('gpu_thread.Stop();') < native_source.index('CancelCompositeGuestActions();') < native_source.index('renderer.reset();')
assert 'PruneCompletedCompositeGuestActions();' in methods[4]
# The GPU can retire a frame before the Host1x signaling callback has
# returned. Pruning must not drop its cancellation receipt in that window.
prune = native_source.split('void PruneCompletedCompositeGuestActions() {', 1)[1].split(
    'void CancelCompositeGuestActions()', 1)[0]
assert 'action.completed->load(std::memory_order_acquire)' in prune
assert 'action.callback_returned->load(std::memory_order_acquire)' in prune
request = native_source.split('void RequestComposite(', 1)[1].split(
    'bool TryWaitForComposite()', 1)[0]
assert request.index('executer();') < request.index(
    'callback_returned->store(true, std::memory_order_release);')
assert 'TrackCompositeGuestAction(syncpoint_manager, id, handle, submitted,' in request
assert 'pending_composite_completion = submitted;' in native_source
assert native_source.index('pending_composite_completion = submitted;') < (
    native_source.index('gpu_thread.TickGPU(is_async);', native_source.index('pending_composite_completion = submitted;')))
assert native_source.count('submitted, composite_layers') >= 1
# Exact selected Vulkan scheduler owners must publish the submitted GPU tick
# and refresh the real device timeline before releasing a guest buffer.
renderer_base = (root / 'encore-active/eden/src/video_core/renderer_base.h').read_text()
renderer_header = (root / 'encore-active/eden/src/video_core/renderer_vulkan/renderer_vulkan.h').read_text()
scheduler_header = (root / 'encore-active/eden/src/video_core/renderer_vulkan/vk_scheduler.h').read_text()
assert 'virtual bool IsCompositeGpuComplete() { return true; }' in renderer_base
assert 'bool IsCompositeGpuComplete() override' in renderer_header
assert 'last_composite_tick.load(std::memory_order_acquire)' in renderer_header
assert 'scheduler.IsRetired(tick)' in renderer_header
assert 'master_semaphore->Refresh();' in scheduler_header.split('bool IsRetired(u64 tick)', 1)[1].split('}', 1)[0]
for name in ('renderer_vulkan.cpp', 'vulkan_renderer.cpp'):
    source = (root / 'encore-active/eden/src/video_core/renderer_vulkan' / name).read_text()
    assert source.count('last_composite_tick.store(scheduler.Flush(*frame->render_ready)') == 1
    assert 'std::memory_order_release' in source.split('last_composite_tick.store(', 1)[1].split(';', 1)[0]
vulkan_source = (root / owners[1]).read_text()
assert 'due_composites.Reached(' in vulkan_source
assert 'submitted->store(true, std::memory_order_release);' in vulkan_source
assert 'pending_composite_completion = submitted;' in vulkan_source
assert 'pending_composite_fence = registration_fence;' in vulkan_source
assert vulkan_source.index('pending_composite_completion = submitted;') < (
    vulkan_source.index('pending_composite_fence = registration_fence;'))
assert 'pending_composite_completion->load(std::memory_order_acquire)' in methods[1]
assert methods[1].index('WaitForSyncOperation(fence);') < (
    methods[1].index('pending_composite_completion->load('))
nvdisp = (root / 'encore-active/eden/src/core/hle/service/nvdrv/devices/nvdisp_disp0.cpp').read_text()
composer = (root / 'encore-active/eden/src/core/hle/service/nvnflinger/hardware_composer.cpp').read_text()
assert 'system.GPU().TryWaitForComposite()' in nvdisp
assert composer.index('if (!nvdisp.TryWaitForComposite()) {') < composer.index('this->ReleaseFramebuffersLocked(display);')
assert composer.index('this->ReleaseFramebuffersLocked(display);') < composer.index('this->CacheFramebufferLocked(*layer, consumer_id)')
code = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <memory>
#include <type_traits>
using u64=std::uint64_t;
struct Renderer {
    std::atomic_bool retired{};
    bool IsCompositeGpuComplete() { return retired.load(std::memory_order_acquire); }
};
struct Fixture {
    u64 pending_composite_fence{};
    std::shared_ptr<std::atomic_bool> pending_composite_completion{};
    std::atomic_bool shutting_down{};
    std::atomic<u64> completed{};
    unsigned waited{};
    unsigned pruned{};
    void PruneCompletedCompositeGuestActions() { ++pruned; }
    Renderer actual_renderer{};
    Renderer* renderer = &actual_renderer;
    u64 CurrentSyncRequestFence() const { return completed.load(std::memory_order_acquire); }
    void WaitForSyncOperation(u64 f) {
        assert(CurrentSyncRequestFence() >= f);
        ++waited;
    }
};
struct GPUOwner : Fixture {
''' + methods[1] + r'''
};
struct NativeGPUOwner : Fixture {
''' + methods[4] + r'''
};
template<class Owner>
void check_contract() {
    Owner owner;
    assert(owner.TryWaitForComposite() && owner.waited == 0);
    owner.pending_composite_fence=12; owner.completed=11;
    owner.pending_composite_completion=std::make_shared<std::atomic_bool>(false);
    for (int i=0;i<200;++i) {
        assert(!owner.TryWaitForComposite());
        assert(owner.pending_composite_fence == 12 && owner.waited == 0);
    }
    // Registering the GPU callback is not proof of an executed composite.
    owner.completed.store(12,std::memory_order_release);
    assert(!owner.TryWaitForComposite());
    assert(owner.pending_composite_fence == 12 && owner.waited == 1);
    owner.pending_composite_completion->store(true,std::memory_order_release);
    // An executed callback is NOT proof that the Vulkan GPU finished
    // sampling the source image. Keep the queue slot owned and retry.
    assert(!owner.TryWaitForComposite());
    assert(owner.pending_composite_fence == 12 && owner.waited == 2);
    owner.actual_renderer.retired.store(true,std::memory_order_release);
    assert(owner.TryWaitForComposite());
    assert(owner.pending_composite_fence == 0 && !owner.pending_composite_completion);
    assert(owner.pruned == (std::is_same_v<Owner, NativeGPUOwner> ? 1U : 0U));
    assert(owner.waited == 3);
    assert(owner.TryWaitForComposite() && owner.waited == 3);
    owner.pending_composite_fence=20;
    owner.pending_composite_completion=std::make_shared<std::atomic_bool>(false);
    owner.shutting_down.store(true,std::memory_order_relaxed);
    assert(owner.TryWaitForComposite());
    assert(owner.pending_composite_fence == 0 && !owner.pending_composite_completion);
    assert(owner.waited == 3);
}
int main() {
    check_contract<GPUOwner>();
    check_contract<NativeGPUOwner>();
}
'''
with tempfile.TemporaryDirectory(prefix='encore-vsync-live-') as tmp:
    source = Path(tmp) / 'probe.cpp'
    target = Path(tmp) / 'probe'
    source.write_text(code)
    subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++20', '-O1', '-g',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    str(source), '-o', str(target)], check=True, timeout=60)
    subprocess.run([str(target)], check=True, timeout=20,
                   env={**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1'})
print('NS2_VSYNC_NONBLOCKING_COMPOSITE_PASS owners=6 Vulkan=2 native_callback=1 gpu_retirement=1 no_premature_release=1')
