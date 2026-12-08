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
assert len(set(methods)) == 1, 'GPU C++ owners have diverged in VSync fence semantics'
nvdisp = (root / 'encore-active/eden/src/core/hle/service/nvdrv/devices/nvdisp_disp0.cpp').read_text()
composer = (root / 'encore-active/eden/src/core/hle/service/nvnflinger/hardware_composer.cpp').read_text()
assert 'system.GPU().TryWaitForComposite()' in nvdisp
assert composer.index('if (!nvdisp.TryWaitForComposite()) {') < composer.index('this->ReleaseFramebuffersLocked(display);')
assert composer.index('this->ReleaseFramebuffersLocked(display);') < composer.index('this->CacheFramebufferLocked(*layer, consumer_id)')
code = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
using u64=std::uint64_t;
struct GPUOwner {
    u64 pending_composite_fence{};
    std::atomic_bool shutting_down{};
    std::atomic<u64> completed{};
    unsigned waited{};
    u64 CurrentSyncRequestFence() const { return completed.load(std::memory_order_acquire); }
    void WaitForSyncOperation(u64 f) {
        assert(CurrentSyncRequestFence() >= f);
        ++waited;
    }
''' + methods[0] + r'''
};
int main() {
    GPUOwner owner;
    assert(owner.TryWaitForComposite() && owner.waited == 0);
    owner.pending_composite_fence=12; owner.completed=11;
    for (int i=0;i<200;++i) {
        assert(!owner.TryWaitForComposite());
        assert(owner.pending_composite_fence == 12 && owner.waited == 0);
    }
    owner.completed.store(12,std::memory_order_release);
    assert(owner.TryWaitForComposite());
    assert(owner.pending_composite_fence == 0 && owner.waited == 1);
    assert(owner.TryWaitForComposite() && owner.waited == 1);
    owner.pending_composite_fence=20;
    owner.shutting_down.store(true,std::memory_order_relaxed);
    assert(owner.TryWaitForComposite());
    assert(owner.pending_composite_fence == 0 && owner.waited == 1);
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
print('NS2_VSYNC_NONBLOCKING_COMPOSITE_PASS owners=6 no_premature_release=1')
