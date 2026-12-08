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
assert len(set(methods[i] for i in (0, 2, 3, 4, 5))) == 1, (
    'Legacy/GL GPU C++ owner admission contract drift')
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
using u64=std::uint64_t;
struct GPUOwner {
    u64 pending_composite_fence{};
    std::shared_ptr<std::atomic_bool> pending_composite_completion{};
    std::atomic_bool shutting_down{};
    std::atomic<u64> completed{};
    unsigned waited{};
    u64 CurrentSyncRequestFence() const { return completed.load(std::memory_order_acquire); }
    void WaitForSyncOperation(u64 f) {
        assert(CurrentSyncRequestFence() >= f);
        ++waited;
    }
''' + methods[1] + r'''
};
int main() {
    GPUOwner owner;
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
    assert(owner.TryWaitForComposite());
    assert(owner.pending_composite_fence == 0 && !owner.pending_composite_completion);
    assert(owner.waited == 2);
    assert(owner.TryWaitForComposite() && owner.waited == 2);
    owner.pending_composite_fence=20;
    owner.pending_composite_completion=std::make_shared<std::atomic_bool>(false);
    owner.shutting_down.store(true,std::memory_order_relaxed);
    assert(owner.TryWaitForComposite());
    assert(owner.pending_composite_fence == 0 && !owner.pending_composite_completion);
    assert(owner.waited == 2);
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
print('NS2_VSYNC_NONBLOCKING_COMPOSITE_PASS owners=6 deferred_host1x=1 no_premature_release=1')
