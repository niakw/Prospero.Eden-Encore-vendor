// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Bounded research TIPC service. GPU VA FDs and notification events have
// real kernel/NVDRV lifetimes; worker submission remains unsupported.
#include <array>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <vector>
#include "core/hle/service/service.h"
#include "core/hle/service/am/service/gpu_worker_shared.h"
#include "core/hle/service/am/service/gpu_session_protocol.h"

namespace Kernel { class KProcess; class KEvent; class KClientSession; }
namespace Service::Nvidia { class Module; namespace Devices { class nvhost_as_gpu; } }
namespace Service::AM {
class IGpuWorker;
class IGpuSession final : public ServiceFramework<IGpuSession> {
public:
    IGpuSession(Core::System& system, std::shared_ptr<Nvidia::Module> module,
                Kernel::KProcess* process, u64 protocol_version);
    Result RegisterAddressSpace(u32 id);
    // Only a registered guest AS from this KProcess may be consumed by GSV.
    [[nodiscard]] std::shared_ptr<Nvidia::Devices::nvhost_as_gpu>
        GetRegisteredAddressSpace(u32 id);
    ~IGpuSession() override;
    Result HandleSyncRequest(Kernel::KServerSession& session, HLERequestContext& ctx) override;
private:
    void Handshake(HLERequestContext& ctx);
    void RejectOpaqueNx2Command(HLERequestContext& ctx);
    void RequestWorker(HLERequestContext& ctx);
    void AcquireWorker(HLERequestContext& ctx);
    void GetNotificationRange(HLERequestContext& ctx);
    void GetNotificationEvent(HLERequestContext& ctx);
    void CreateAddressSpace(HLERequestContext& ctx);
    void SynchronizeAddressSpace(HLERequestContext& ctx);
    void GetUserPartition(HLERequestContext& ctx);
    void GetGsvPartition(HLERequestContext& ctx);
    void GetVaRange(HLERequestContext& ctx);
    void CreateGraphicsDevice(HLERequestContext& ctx);
    void DestroyGraphicsDevice(HLERequestContext& ctx);
    [[nodiscard]] std::shared_ptr<Nvidia::Devices::nvhost_as_gpu>
        ResolveOpenedAddressSpace(u32 id);
    std::mutex m_lock;
    // Module must be initialized before constructing the shared FD owner.
    std::shared_ptr<Nvidia::Module> m_module;
    std::shared_ptr<GpuWorkerSharedState> m_shared;
    Kernel::KProcess* const m_process;
    const u64 m_protocol_version;
    // Firmware-19 GPU-session ABI v2 creates one worker KSession at TIPC 21
    // and transfers references to that same client endpoint at TIPC 22.
    Kernel::KClientSession* m_legacy_worker{};
    // ABI v4 keeps the worker implementation and creates a fresh raw session
    // for each TIPC 22. Lichii/Eglantine return that session as a COPY handle,
    // so retain each creator client reference until this parent session dies.
    std::shared_ptr<IGpuWorker> m_worker;
    std::vector<Kernel::KClientSession*> m_worker_clients;
    // Device identities live in GpuWorkerSharedState so worker sessions retain
    // the same validated NVDRV objects after this parent session dies.

};
} // namespace Service::AM
