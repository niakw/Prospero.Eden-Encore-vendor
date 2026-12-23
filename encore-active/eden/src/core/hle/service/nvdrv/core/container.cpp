#include "core/core.h"
#include <utility>
// SPDX-FileCopyrightText: 2022 yuzu Emulator Project
// SPDX-FileCopyrightText: 2022 Skyline Team and Contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <limits>
#include <vector>

#include "core/hle/kernel/k_process.h"
#include "core/hle/service/nvdrv/core/container.h"
#include "core/hle/service/nvdrv/core/heap_mapper.h"
#include "core/hle/service/nvdrv/core/nvmap.h"
#include "core/hle/service/nvdrv/core/syncpoint_manager.h"
#include "core/memory.h"
#include "video_core/host1x/host1x.h"

namespace Service::Nvidia::NvCore {

Session::Session(SessionId id_, Kernel::KProcess* process_, Core::Asid asid_)
    : id{id_}, process{process_}, asid{asid_}, has_preallocated_area{}, mapper{}, is_active{} {}

Session::~Session() = default;

struct ContainerImpl {
    explicit ContainerImpl(Container& core, Tegra::Host1x::Host1x& host1x_)
        : host1x{host1x_}, file{core, host1x_}, manager{host1x_}, device_file_data{} {}
    Tegra::Host1x::Host1x& host1x;
    NvMap file;
    SyncpointManager manager;
    Container::Host1xDeviceFileData device_file_data;
    std::deque<Session> sessions;
    size_t new_ids{};
    std::deque<size_t> id_pool;
    std::mutex session_guard;
};

Container::Container(Tegra::Host1x::Host1x& host1x_) {
    impl = std::make_unique<ContainerImpl>(*this, host1x_);
}

Container::~Container() = default;

SessionId Container::OpenSession(Kernel::KProcess* process) {
    using namespace Common::Literals;

    std::scoped_lock lk(impl->session_guard);
    for (auto& session : impl->sessions) {
        if (!session.is_active) {
            continue;
        }
        if (session.process == process) {
            session.ref_count++;
            return session.id;
        }
    }
    size_t new_id{};
    auto* memory_interface = &process->GetMemory();
    auto& smmu = impl->host1x.MemoryManager();
    auto asid = smmu.RegisterProcess(memory_interface);
    if (!impl->id_pool.empty()) {
        new_id = impl->id_pool.front();
        impl->id_pool.pop_front();
        impl->sessions[new_id] = Session{SessionId{new_id}, process, asid};
    } else {
        new_id = impl->new_ids++;
        impl->sessions.emplace_back(SessionId{new_id}, process, asid);
    }
    auto& session = impl->sessions[new_id];
    process->Open(impl->host1x.System().Kernel()); // Paired with the final CloseSession after SMMU unregistration.
    session.is_active = true;
    session.ref_count = 1;
    // Optimization
    if (process->IsApplication()) {
        auto& page_table = process->GetPageTable().GetBasePageTable();
        auto heap_start = page_table.GetHeapRegionStart();

        Kernel::KProcessAddress cur_addr = heap_start;
        size_t region_size = 0;
        VAddr region_start = 0;
        while (true) {
            Kernel::KMemoryInfo mem_info{};
            Kernel::Svc::PageInfo page_info{};
            R_ASSERT(page_table.QueryInfo(std::addressof(mem_info), std::addressof(page_info),
                                          cur_addr));
            auto svc_mem_info = mem_info.GetSvcMemoryInfo();

            // Check if this memory block is heap.
            if (svc_mem_info.state == Kernel::Svc::MemoryState::Normal) {
                if (region_start + region_size == svc_mem_info.base_address) {
                    region_size += svc_mem_info.size;
                } else if (svc_mem_info.size > region_size) {
                    region_size = svc_mem_info.size;
                    region_start = svc_mem_info.base_address;
                }
            }

            // Check if we're done.
            const uintptr_t next_address = svc_mem_info.base_address + svc_mem_info.size;
            if (next_address <= GetInteger(cur_addr)) {
                break;
            }

            cur_addr = next_address;
        }
        session.has_preallocated_area = false;
        auto start_region = region_size >= 32_MiB ? smmu.Allocate(region_size) : 0;
        if (start_region != 0) {
            session.mapper = std::make_unique<HeapMapper>(region_start, start_region, region_size,
                                                          asid, impl->host1x);
            smmu.TrackContinuity(start_region, region_start, region_size, asid);
            session.has_preallocated_area = true;
            LOG_DEBUG(Debug, "Preallocation created!");
        }
    }
    return SessionId{new_id};
}

bool Container::RetainSession(SessionId id, const Kernel::KProcess* process) {
    if (!process) return false;
    const std::scoped_lock lock{impl->session_guard};
    if (id.id >= impl->sessions.size()) return false;
    auto& session = impl->sessions[id.id];
    if (!session.is_active || session.process != process || session.ref_count <= 0 ||
        session.ref_count == std::numeric_limits<s32>::max())
        return false;
    ++session.ref_count;
    return true;
}

std::optional<SessionId> Container::RetainSessionForHandle(u32 handle_id) {
    // CloseSession takes session_guard before draining NvMap handles.
    // Take locks in the same order, so a failed/stale handle can never
    // acquire a lease on an ASID that is being destroyed.
    const std::scoped_lock session_lock{impl->session_guard};
    const auto handle = impl->file.GetHandle(handle_id);
    if (!handle) return std::nullopt;
    const std::scoped_lock handle_lock{handle->mutex};
    if (!handle->allocated || handle->native_retired ||
        (handle->dupes <= 0 && handle->internal_dupes <= 0) ||
        handle->session_id.id >= impl->sessions.size())
        return std::nullopt;
    auto& session = impl->sessions[handle->session_id.id];
    if (!session.is_active || !session.process || session.ref_count <= 0 ||
        session.ref_count == std::numeric_limits<s32>::max())
        return std::nullopt;
    ++session.ref_count;
    return session.id;
}

void Container::CloseSession(SessionId session_id) {
    // Destroyed after the session is closed and unlocked: the last handle can end its process.
    std::vector<std::shared_ptr<NvMap::Handle>> released;
    std::unique_lock lk(impl->session_guard);
    // SessionId originates in the NVDRV FD table; stale and malformed FDs
    // must not index outside the stable deque or close a reused ASID twice.
    // Keep the existing lock through NvMap cleanup: the cleanup may call
    // GetSession recursively and already depends on that ordering.
    if (session_id.id >= impl->sessions.size()) {
        return;
    }
    auto& session = impl->sessions[session_id.id];
    if (!session.is_active || session.ref_count <= 0 || !session.process) {
        return;
    }
    if (--session.ref_count > 0) {
        return;
    }
    released = impl->file.UnmapAllHandles(session_id);
    auto& smmu = impl->host1x.MemoryManager();
    if (session.has_preallocated_area) {
        const DAddr region_start = session.mapper->GetRegionStart();
        const size_t region_size = session.mapper->GetRegionSize();
        session.mapper.reset();
        smmu.Free(region_start, region_size);
        session.has_preallocated_area = false;
    }
    session.is_active = false;
    smmu.UnregisterProcess(impl->sessions[session_id.id].asid);
    impl->id_pool.emplace_front(session_id.id);
    auto* process = std::exchange(session.process, nullptr);
    lk.unlock(); // Process finalization may close other services.
    process->Close(impl->host1x.System().Kernel());
}

Session* Container::GetSession(SessionId session_id) {
    // FD-derived IDs must not index past the deque or borrow closed sessions.
    // This is a lookup guard, not a lifetime lease across concurrent Close.
    std::atomic_thread_fence(std::memory_order_acquire);
    if (session_id.id >= impl->sessions.size()) {
        return nullptr;
    }
    auto& session = impl->sessions[session_id.id];
    return session.is_active && session.process ? &session : nullptr;
}

NvMap& Container::GetNvMapFile() {
    return impl->file;
}

const NvMap& Container::GetNvMapFile() const {
    return impl->file;
}

Container::Host1xDeviceFileData& Container::Host1xDeviceFile() {
    return impl->device_file_data;
}

const Container::Host1xDeviceFileData& Container::Host1xDeviceFile() const {
    return impl->device_file_data;
}

SyncpointManager& Container::GetSyncpointManager() {
    return impl->manager;
}

const SyncpointManager& Container::GetSyncpointManager() const {
    return impl->manager;
}

} // namespace Service::Nvidia::NvCore
