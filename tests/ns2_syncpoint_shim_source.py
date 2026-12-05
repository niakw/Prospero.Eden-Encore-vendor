#!/usr/bin/env python3
from pathlib import Path
R=Path(__file__).resolve().parents[1]
pinned=(R/"sources/eden/src/video_core/memory_manager.h").read_text()
mmh=(R/"encore-active/eden/src/video_core/memory_manager_deferred.h").read_text()
native=(R/"encore-active/eden/src/video_core/memory_manager.h").read_text()
mmc=(R/"encore-active/eden/src/video_core/memory_manager.cpp").read_text()
ash=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.h").read_text()
asc=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.cpp").read_text()
for s in ("void SetNativeSyncpointShim(GPUVAddr address);",
          "static constexpr u32 NumShimSyncpoints = 192;",
          "std::atomic<GPUVAddr> native_syncpoint_shim{0};"):
    assert s in mmh and s in native,s
for s in ("SetNativeSyncpointShim", "NumShimSyncpoints", "native_syncpoint_shim"):
    assert s not in pinned,s
assert 'bool EnqueueDeferredCPUWrite(u64 address, u64 size);' in mmh
assert '::Eden::GpuDeferredWrite::Queue deferred_cpu_write_queue;' in mmh
assert "EnableNativeTiling()" in native and "UsesNativeTiling() const" in native
assert "EnqueueDeferredCPUWrite" not in native
for s in ("void MemoryManager::SetNativeSyncpointShim",
          "GetNativeShimSyncpointValue(",
          "native_syncpoint_shim.load(std::memory_order_acquire)",
          "shim_bytes"):
    assert s in mmc,s
for s in ("case 0xb:", "Nx2GetSyncpointShimInfo",
          "vm.va_range_end - VM::YUZU_PAGESIZE",
          "gmmu->SetNativeSyncpointShim(address)",
          "params.count = Tegra::MemoryManager::NumNativeShimSyncpoints;",
          "EDEN_NS2_SYNCPOINT_SHIM"):
    assert s in asc,s
assert "IoctlNx2SyncpointShimInfo" in ash
block=asc.split("NvResult nvhost_as_gpu::Nx2GetSyncpointShimInfo",1)[1].split(
    "NvResult nvhost_as_gpu::AllocAsEx",1)[0]
for forbidden in ("PinHandle(", "Allocate(", "MapNative4K(", "sceKernelAllocate", "512_MiB"):
    assert forbidden not in block,forbidden
for token in (
    "const bool imported = m_native_vm_id != 0;",
    "const u32 stride = imported ? Tegra::MemoryManager::NativePagedSyncpointStride",
    " : sizeof(u32);",
    "const u64 address = imported ? vm.va_range_end",
    " : vm.va_range_end - VM::YUZU_PAGESIZE;",
    "address != NativeNs2GpuVaSmallSplit",
    "vm.va_range_split != address",
    "NativeNs2GpuVaEnd - address",
    "if (!nx2_syncpoint_shim)",
    "if (imported)\n            gmmu->SetNativePagedSyncpointShim(address);\n        else\n            gmmu->SetNativeSyncpointShim(address);",
    "params.address = address;",
    "params.stride = stride;",
    "params.count = Tegra::MemoryManager::NumNativeShimSyncpoints;",
):
    assert token in block, token
for token in (
    "static constexpr u32 NumNativeShimSyncpoints = 288;",
    "static constexpr u32 NativePagedSyncpointStride = 0x1000;",
    "void SetNativePagedSyncpointShim(GPUVAddr address);",
    "GetNativeSyncpointShimStride() const noexcept",
    "native_syncpoint_stride.load(std::memory_order_relaxed)",
    "std::atomic<u32> native_syncpoint_stride{sizeof(u32)};",
):
    assert token in native, token
for method, stride in (("SetNativeSyncpointShim", "sizeof(u32)"),
                       ("SetNativePagedSyncpointShim", "NativePagedSyncpointStride")):
    body=mmc.split(f"void MemoryManager::{method}(GPUVAddr address) {{",1)[1].split("\n}",1)[0]
    stride_store=f"native_syncpoint_stride.store({stride}, std::memory_order_relaxed);"
    base_store="native_syncpoint_shim.store(address, std::memory_order_release);"
    assert stride_store in body and base_store in body, method
    assert body.index(stride_store) < body.index(base_store), method
scalar=mmc.split("T MemoryManager::Read(GPUVAddr addr) const {",1)[1].split("\n}",1)[0]
read=mmc.split("void MemoryManager::ReadBlockImpl(",1)[1].split("auto set_to_zero",1)[0]
for token in (
    "const u64 stride = GetNativeSyncpointShimStride();",
    "const u64 shim_bytes = u64{NumNativeShimSyncpoints} * stride;",
    "offset < shim_bytes && sizeof(T) <= shim_bytes - offset",
    "offset % stride == 0",
    "static_cast<u32>(offset / stride)",
    "ReadBlockUnsafe(addr, &shim_value, sizeof(T));",
):
    assert token in scalar, token
for token in (
    "const std::size_t stride = GetNativeSyncpointShimStride();",
    "const u64 shim_bytes = u64{NumNativeShimSyncpoints} * stride;",
    "rel < shim_bytes && size <= shim_bytes - rel",
    "rel % stride",
    "stride - in_stride",
    "in_stride < sizeof(u32)",
    "static_cast<u32>(rel / stride)",
    "sizeof(u32) - in_stride",
    "std::memset(out + copied, 0, amount - copied);",
):
    assert token in read, token
gpu=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_gpu.cpp").read_text()
gpuh=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_gpu.h").read_text()
for h in (mmh,native):
    assert "GPUVAddr GetNativeSyncpointShim() const noexcept" in h
    assert "native_syncpoint_shim.load(std::memory_order_acquire)" in h
assert "struct IoctlGetUserSyncpoint {" in gpuh
assert "static_assert(sizeof(IoctlGetUserSyncpoint) == 16);" in gpuh
assert "case 0x1e: { // Switch 2 NVGPU_IOCTL_CHANNEL_GET_USER_SYNCPOINT" in gpu
assert "command.raw != 0xC010481EU" in gpu
sync=gpu.split("NvResult nvhost_gpu::GetUserSyncpoint(IoctlGetUserSyncpoint& params, DeviceFD fd) {",1)[1].split("\n}",1)[0]
for token in ("UsesNativeAbi(fd)", "ValidateChannelOwner(fd, program_id)",
              "channel_state->memory_manager->GetNativeSyncpointShim()",
              "IsSyncpointAllocated(channel_syncpoint)",
              "GetGuestSyncpointValue(channel_syncpoint)",
              "const u64 stride = channel_state->memory_manager->GetNativeSyncpointShimStride();",
              "u64{channel_syncpoint} * stride)",
              "params.gpu_va = shim + u64{channel_syncpoint} * stride;",
              "params.syncpoint_id = channel_syncpoint",
              "params.syncpoint_max = current"):
    assert token in sync,token
assert "GetSyncpointFence(channel_syncpoint)" not in sync
assert sync.index("GetNativeSyncpointShim()") < sync.index("GetNativeSyncpointShimStride()") < sync.index("params.gpu_va = shim")
assert sync.index("GetGuestSyncpointValue(channel_syncpoint)") < sync.index("params.syncpoint_max = current")
print("NS2_SYNCPOINT_SHIM_SOURCE_PASS ioctl=0xB host1x=192 native_words=288 compact_stride=4 imported_stride=4096 physical_bytes=0 upstream=12125bc pinned_eden=immutable selected_header=native_tiling_production experimental_guest_bridge=separate")
