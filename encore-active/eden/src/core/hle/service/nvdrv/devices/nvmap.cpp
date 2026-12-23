// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstring>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/logging.h"
#include "core/core.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/service/nvdrv/core/container.h"
#include "core/hle/service/nvdrv/core/nvmap.h"
#include "core/hle/service/nvdrv/devices/ioctl_serialization.h"
#include "core/hle/service/nvdrv/devices/nvmap.h"
#include "core/memory.h"

using Core::Memory::YUZU_PAGESIZE;

namespace Service::Nvidia::Devices {

nvmap::nvmap(Core::System& system_, NvCore::Container& container_)
    : nvdevice{system_}, container{container_}, file{container.GetNvMapFile()} {}

nvmap::~nvmap() = default;

NvResult nvmap::Ioctl1(DeviceFD fd, Ioctl command, std::span<const u8> input,
                       std::span<u8> output) {
    switch (command.group) {
    case 0x1:
        switch (command.cmd) {
        case 0x1:
            return WrapFixed(this, &nvmap::IocCreate, input, output);
        case 0x3:
            return WrapFixed(this, &nvmap::IocFromId, input, output);
        case 0x4:
            return WrapFixed(this, &nvmap::IocAlloc, input, output, fd);
        case 0x5:
            return WrapFixed(this, &nvmap::IocFree, input, output, fd);
        case 0x9:
            return WrapFixed(this, &nvmap::IocParam, input, output);
        case 0xe:
            return WrapFixed(this, &nvmap::IocGetId, input, output);
        default:
            break;
        }
        break;
    default:
        break;
    }

    UNIMPLEMENTED_MSG("Unimplemented ioctl={:08X}", command.raw);
    return NvResult::NotImplemented;
}

NvResult nvmap::Ioctl2(DeviceFD fd, Ioctl command, std::span<const u8> input,
                       std::span<const u8> inline_input, std::span<u8> output) {
    UNIMPLEMENTED_MSG("Unimplemented ioctl={:08X}", command.raw);
    return NvResult::NotImplemented;
}

NvResult nvmap::Ioctl3(DeviceFD fd, Ioctl command, std::span<const u8> input, std::span<u8> output,
                       std::span<u8> inline_output) {
    UNIMPLEMENTED_MSG("Unimplemented ioctl={:08X}", command.raw);
    return NvResult::NotImplemented;
}

void nvmap::OnOpen(NvCore::SessionId session_id, DeviceFD fd) {
    sessions[fd] = session_id;
}
void nvmap::OnClose(DeviceFD fd) {
    auto it = sessions.find(fd);
    if (it != sessions.end()) {
        sessions.erase(it);
    }
}

NvResult nvmap::IocCreate(IocCreateParams& params) {
    LOG_DEBUG(Service_NVDRV, "called, size={:#08x}", params.size);

    std::shared_ptr<NvCore::NvMap::Handle> handle_description{};
    auto result =
        file.CreateHandle(Common::AlignUp(params.size, YUZU_PAGESIZE), handle_description);
    if (result != NvResult::Success) {
        LOG_CRITICAL(Service_NVDRV, "Failed to create Object");
        return result;
    }
    handle_description->orig_size = params.size; // Orig size is the unaligned size
    params.handle = handle_description->id;
    LOG_DEBUG(Service_NVDRV, "handle: {}, size: {:#x}", handle_description->id, params.size);

    return NvResult::Success;
}

NvResult nvmap::IocAlloc(IocAllocParams& params, DeviceFD fd) {
    LOG_DEBUG(Service_NVDRV, "called, addr={:X}", params.address);

    if (!params.handle) {
        LOG_CRITICAL(Service_NVDRV, "Handle is 0");
        return NvResult::BadValue;
    }

    if ((params.align - 1) & params.align) {
        LOG_CRITICAL(Service_NVDRV, "Incorrect alignment used, alignment={:08X}", params.align);
        return NvResult::BadValue;
    }

    // Force page size alignment at a minimum
    if (params.align < YUZU_PAGESIZE) {
        params.align = YUZU_PAGESIZE;
    }

    auto handle_description{file.GetHandle(params.handle)};
    if (!handle_description) {
        LOG_CRITICAL(Service_NVDRV, "Object does not exist, handle={:08X}", params.handle);
        return NvResult::BadValue;
    }

    if (handle_description->allocated) {
        LOG_CRITICAL(Service_NVDRV, "Object is already allocated, handle={:08X}", params.handle);
        return NvResult::InsufficientMemory;
    }

    // A zero CPU backing cannot be pinned into the guest process address space.
    // Do not report success with a handle whose pages do not exist: FC27's
    // observed failure otherwise cascades into writes to address 0.
    if (!params.address) {
        LOG_ERROR(Service_NVDRV, "EDEN_NVMAP_REJECT_ZERO_ADDRESS handle={:08X} size={:X}",
                  params.handle, handle_description->size);
        return NvResult::BadValue;
    }

    // Never manufacture an NVDRV session when the caller supplies a stale FD.
    // Verify ownership before Handle::Alloc mutates its allocated state.
    const auto session_it = sessions.find(fd);
    if (session_it == sessions.end()) {
        return NvResult::BadValue;
    }
    auto* const session = container.GetSession(session_it->second);
    if (!session || !session->process) {
        return NvResult::BadValue;
    }
    const auto result = handle_description->Alloc(params.flags, params.align, params.kind,
                                                  params.address, session_it->second);
    if (result != NvResult::Success) {
        LOG_CRITICAL(Service_NVDRV, "Object failed to allocate, handle={:08X}", params.handle);
        return result;
    }
    bool is_out_io{};
    auto* const process = session->process;
    // Both Linux and PS5 must execute the device lock even in release builds.
    const auto map_result = process->GetPageTable().LockForMapDeviceAddressSpace(
        &is_out_io, handle_description->address, handle_description->size,
        Kernel::KMemoryPermission::None, true, false);
    if (!map_result.IsSuccess()) {
        // Handle::Alloc has already set allocated=true; without rollback,
        // the guest receives a successful nvmap allocation for unmapped pages.
        // No device lock was acquired on this failure path, so NEVER unlock.
        LOG_ERROR(Service_NVDRV,
                  "EDEN_NVMAP_MAP_FAILED handle={:08X} addr={:X} size={:X}",
                  params.handle, handle_description->address, handle_description->size);
#ifdef PS5_NATIVE
        // FC27 reports only the failed range. On the already-fatal path,
        // capture the actual page-table blocks (bounded, no memory dump) so
        // the next console log distinguishes Contains from mixed state,
        // permission or attribute blocks without weakening the device lock.
        static std::atomic<unsigned> map_failures{0};
        const auto failure_index =
            map_failures.fetch_add(1, std::memory_order_relaxed) + 1;
        if (failure_index <= 8) {
            const u64 range_start = handle_description->address;
            const u64 range_size = handle_description->size;
            const u64 range_limit = u64{1} << 63;
            const bool range_end_ok = range_size <= range_limit - range_start;
            const u64 range_end = range_end_ok ? range_start + range_size
                                                : range_limit;
            std::fprintf(stderr,
                         "EDEN_NVMAP_MAP_FAILED_DETAIL n=%u handle=%08x addr=%llx "
                         "size=%llx rc=0x%x contains=%u\n",
                         failure_index, static_cast<unsigned>(params.handle),
                         static_cast<unsigned long long>(range_start),
                         static_cast<unsigned long long>(range_size),
                         static_cast<unsigned>(map_result.raw),
                         static_cast<unsigned>(process->GetPageTable().Contains(
                             handle_description->address, handle_description->size)));
            u64 cursor = range_start;
            for (unsigned block_index = 0;
                 block_index < 16 && cursor < range_end; ++block_index) {
                Kernel::KMemoryInfo info{};
                Kernel::Svc::PageInfo page_info{};
                const auto query = process->GetPageTable().QueryInfo(
                    &info, &page_info, cursor);
                if (query.IsError()) {
                    std::fprintf(stderr,
                                 "EDEN_NVMAP_MAP_BLOCK n=%u idx=%u addr=%llx rc=0x%x\n",
                                 failure_index, block_index,
                                 static_cast<unsigned long long>(cursor),
                                 static_cast<unsigned>(query.raw));
                    break;
                }
                std::fprintf(stderr,
                             "EDEN_NVMAP_MAP_BLOCK n=%u idx=%u addr=%llx size=%llx "
                             "state=0x%x perm=0x%x attr=0x%x orig_perm=0x%x "
                             "use=%u ipc=%u\n",
                             failure_index, block_index,
                             static_cast<unsigned long long>(info.m_address),
                             static_cast<unsigned long long>(info.m_size),
                             static_cast<unsigned>(info.m_state),
                             static_cast<unsigned>(info.m_permission),
                             static_cast<unsigned>(info.m_attribute),
                             static_cast<unsigned>(info.m_original_permission),
                             static_cast<unsigned>(info.m_device_use_count),
                             static_cast<unsigned>(info.m_ipc_lock_count));
                const u64 block_end = info.GetEndAddress();
                if (block_end <= cursor) break;
                cursor = block_end;
            }
            if (cursor < range_end) {
                std::fprintf(stderr,
                             "EDEN_NVMAP_MAP_BLOCK n=%u truncated next=%llx end=%llx\n",
                             failure_index,
                             static_cast<unsigned long long>(cursor),
                             static_cast<unsigned long long>(range_end));
            }
        }
#endif
        {
            std::scoped_lock lock(handle_description->mutex);
            handle_description->allocated = false;
            handle_description->address = 0;
            handle_description->device_locked = false;
        }
        return NvResult::BadValue;
    }
    {
        const std::scoped_lock lock(handle_description->mutex);
        // The allocated handle retains the exact originating KProcess.
        // This owns ONE page-table share until its final shared_ptr expires.
        handle_description->device_share_owner.SetObject(process);
        handle_description->device_locked = true;
    }
    return result;
}

NvResult nvmap::IocGetId(IocGetIdParams& params) {
    LOG_DEBUG(Service_NVDRV, "called");

    // See the comment in FromId for extra info on this function
    if (!params.handle) {
        LOG_CRITICAL(Service_NVDRV, "Error!");
        return NvResult::BadValue;
    }

    auto handle_description{file.GetHandle(params.handle)};
    if (!handle_description) {
        LOG_CRITICAL(Service_NVDRV, "Error!");
        return NvResult::AccessDenied; // This will always return EPERM irrespective of if the
                                       // handle exists or not
    }

    params.id = handle_description->id;
    return NvResult::Success;
}

NvResult nvmap::IocFromId(IocFromIdParams& params) {
    LOG_DEBUG(Service_NVDRV, "called, id:{}", params.id);

    // Handles and IDs are always the same value in nvmap however IDs can be used globally given the
    // right permissions.
    // Since we don't plan on ever supporting multiprocess we can skip implementing handle refs and
    // so this function just does simple validation and passes through the handle id.
    if (!params.id) {
        LOG_CRITICAL(Service_NVDRV, "Zero Id is invalid!");
        return NvResult::BadValue;
    }

    auto handle_description{file.GetHandle(params.id)};
    if (!handle_description) {
        LOG_CRITICAL(Service_NVDRV, "Unregistered handle!");
        return NvResult::BadValue;
    }

    auto result = handle_description->Duplicate(false);
    if (result != NvResult::Success) {
        LOG_CRITICAL(Service_NVDRV, "Could not duplicate handle!");
        return result;
    }
    params.handle = handle_description->id;
    return NvResult::Success;
}

NvResult nvmap::IocParam(IocParamParams& params) {
    enum class ParamTypes { Size = 1, Alignment = 2, Base = 3, Heap = 4, Kind = 5, Compr = 6 };

    LOG_DEBUG(Service_NVDRV, "called type={}", params.param);

    if (!params.handle) {
        LOG_CRITICAL(Service_NVDRV, "Invalid handle!");
        return NvResult::BadValue;
    }

    auto handle_description{file.GetHandle(params.handle)};
    if (!handle_description) {
        LOG_CRITICAL(Service_NVDRV, "Not registered handle!");
        return NvResult::BadValue;
    }

    switch (params.param) {
    case HandleParameterType::Size:
        params.result = static_cast<u32_le>(handle_description->orig_size);
        break;
    case HandleParameterType::Alignment:
        params.result = static_cast<u32_le>(handle_description->align);
        break;
    case HandleParameterType::Base:
        params.result = static_cast<u32_le>(-22); // posix EINVAL
        break;
    case HandleParameterType::Heap:
        if (handle_description->allocated)
            params.result = 0x40000000;
        else
            params.result = 0;
        break;
    case HandleParameterType::Kind:
        params.result = handle_description->kind;
        break;
    case HandleParameterType::IsSharedMemMapped:
        params.result = handle_description->is_shared_mem_mapped;
        break;
    default:
        return NvResult::BadValue;
    }

    return NvResult::Success;
}

NvResult nvmap::IocFree(IocFreeParams& params, DeviceFD fd) {
    LOG_DEBUG(Service_NVDRV, "called");

    if (!params.handle) {
        LOG_CRITICAL(Service_NVDRV, "Handle null freed?");
        return NvResult::Success;
    }

    const auto session_it = sessions.find(fd);
    if (session_it == sessions.end()) {
        return NvResult::BadValue;
    }
    auto* const session = container.GetSession(session_it->second);
    if (!session || !session->process) {
        return NvResult::BadValue;
    }
    if (auto freeInfo{file.FreeHandle(params.handle, false)}) {
        // A successful IocAlloc owns one device page-table share in its
        // NvMap::Handle, not in this ioctl or the caller's FD. FreeHandle
        // may leave other owners alive and must never unlock early.
        params.address = freeInfo->address;
        params.size = static_cast<u32>(freeInfo->size);
        params.flags.raw = 0;
        params.flags.map_uncached.Assign(freeInfo->was_uncached);
    } else {
        // This is possible when there's internal dups or other duplicates.
    }

    return NvResult::Success;
}

} // namespace Service::Nvidia::Devices
