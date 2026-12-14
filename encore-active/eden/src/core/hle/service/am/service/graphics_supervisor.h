// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Bounded research-only supervisor. The upstream NVDRV/VI2 implementation
// remains unported; command 497 yields metadata-only IGpuSession.
#include <memory>
#include <map>
#include <optional>
#include <mutex>
#include <vector>
#include <span>
#include "core/hle/service/service.h"
#include "core/hle/service/am/service/graphics_supervisor_bootstrap.h"
#include "core/hle/service/am/service/graphics_supervisor_protocol.h"
#include "core/hle/service/am/service/native_image_layout.h"
namespace Kernel { class KProcess; class KTransferMemory; }
namespace Service::Nvidia { class Module; class NVDRV; namespace Devices { class nvhost_as_gpu; } }
namespace Service::AM {
class IGpuSession;
class IGraphicsVideoDecoderSession;
struct NativeSyncptState;
class IGraphicsSupervisor final : public ServiceFramework<IGraphicsSupervisor> {
public:
    IGraphicsSupervisor(Core::System& system, Kernel::KProcess* process, u64 aruid);
    ~IGraphicsSupervisor() override;
    [[nodiscard]] std::weak_ptr<void> GetLifetimeToken() const { return m_lifetime_token; }
    Result HandleSyncRequest(Kernel::KServerSession& session, HLERequestContext& ctx) override;
    struct PresentImage {
        std::array<u32,16> layout{};
        u32 buffer_id{};
        u32 offset{};
        std::shared_ptr<Nvidia::Module> module;
        // Temporary internal duplicate closes the GetPresentImage ->
        // GraphicBuffer::DuplicateHandle race with guest handle retirement.
        std::shared_ptr<u32> lease;
    };
    [[nodiscard]] std::optional<PresentImage> GetPresentImage(u32 id);
private:
    friend class IGraphicsVideoDecoderSession;
    struct VideoSurface {
        u32 image_id{};
        u32 backing{};
        u64 address{};
        u32 width{};
        u32 height{};
        NativeVideoImageLayout layout{};
        bool gpu_mapped{}; // An active 426 map consumes block-linear RGB images.
    };
    [[nodiscard]] std::optional<VideoSurface> LookupVideoSurface(u32 image_id);
    [[nodiscard]] bool WriteVideoSurface(u32 image_id, const VideoSurface& expected,
                                         std::span<const u8> pixels);
    void UnavailableVideoEncoder(HLERequestContext& ctx);
    void UnavailableDocumentedFeature(HLERequestContext& ctx);
    void InitializeVideoCodecContext(HLERequestContext& ctx);
    void ReleaseVideoDecoderAccess(HLERequestContext& ctx);
    void OpenVideoDecoderSession(HLERequestContext& ctx);
    void OpenVideoDecoderChildSession(HLERequestContext& ctx);
    void Initialize(HLERequestContext& ctx);
    void BindProcess(HLERequestContext& ctx);
    void CompleteBootstrap(HLERequestContext& ctx);
    void QuerySessionMode(HLERequestContext& ctx);
    void InitializeGpuContext(HLERequestContext& ctx);
    void CheckInterModuleImagePermission(HLERequestContext& ctx);
    void CheckGpuPermission494(HLERequestContext& ctx);
    void DestroyGpuContext(HLERequestContext& ctx);
    void CreateSyncptContext(HLERequestContext& ctx);
    void OpenSyncptSession(HLERequestContext& ctx);
    void AttachSyncptMemory(HLERequestContext& ctx);
    void OpenGpuSession(HLERequestContext& ctx);
    void QueryDonatedTransferMemoryUsage(HLERequestContext& ctx);
    void OpenNvsrvSession(HLERequestContext& ctx);
    void QueryNvDrvTransferMemoryUsage(HLERequestContext& ctx);
    void InitializeFeatureContext(HLERequestContext& ctx);
    void OpenCameraSession(HLERequestContext& ctx);
    void DestroyCameraContext(HLERequestContext& ctx);
    void OpenChatSession(HLERequestContext& ctx);
    void InitializeDisplayContext(HLERequestContext& ctx);
    void FinalizeDisplayContext(HLERequestContext& ctx);
    void OpenDisplaySession(HLERequestContext& ctx);
    void OpenGpuTimeSession(HLERequestContext& ctx);
    void BootNativeMemoryManagement(HLERequestContext& ctx);
    void ConfigureGraphicsFrameContext(HLERequestContext& ctx);
    void SetGraphicsFrameMode(HLERequestContext& ctx);
    void CreateNativeMemory(HLERequestContext& ctx);
    void DestroyNativeMemory(HLERequestContext& ctx);
    // Caller holds m_native_memory_mutex; retry only the unfinished stage.
    Result ReleaseNativeMemory(u32 id);
    void BindNativeTransferMemory(HLERequestContext& ctx);
    void BindNativeMemory(HLERequestContext& ctx);
    void BindNativeGpuMemory(HLERequestContext& ctx);
    // Caller owns m_native_memory_mutex; shared by TIPC 114 and 423.
    Result BindNativeMemoryBacking(u32 id, u64 address, u64 size, u64 flags, u64 offset);
    void CreateNativeImage(HLERequestContext& ctx);
    void DestroyNativeImage(HLERequestContext& ctx);
    void ConfigureNativeWindowImagePool(HLERequestContext& ctx);
    void CalculateNativeImageSize(HLERequestContext& ctx);
    void CalculateNativeImageRequirements(HLERequestContext& ctx);
    void CalculateFeatureImagePoolRequirements(HLERequestContext& ctx);
    void RegisterGpuAddressSpace(HLERequestContext& ctx);
    // Upstream TIPC 911/912 and 426/427/428: native video pools only.
    void CalculateDecoderImagePoolBuffer(HLERequestContext& ctx);
    void CreateVideoImagePool(HLERequestContext& ctx);
    void DestroyVideoImagePool(HLERequestContext& ctx);
    void MapVideoGpuImage(HLERequestContext& ctx);
    void UnmapVideoGpuImage(HLERequestContext& ctx);
    void QueryVideoGpuImage(HLERequestContext& ctx);
    void GetCpuVideoImageDescriptor(HLERequestContext& ctx);
    [[nodiscard]] std::shared_ptr<Nvidia::Devices::nvhost_as_gpu>
        FindRegisteredGpuAddressSpace(u32 fd);
    // First member, destroyed last: a new root cannot be admitted while
    // this handler still owns GSV resources, even during its destructor.
    const std::shared_ptr<void> m_lifetime_token{std::make_shared<int>(0)};
    Kernel::KProcess* const m_process;
    GraphicsSupervisorBootstrap::State m_bootstrap;
    const u64 m_aruid;
    bool m_display_ready{};
    // Number of successfully published 602 camera child contexts awaiting
    // the SDK's explicit GSV 603 logical finalization.
    u32 m_camera_contexts{};
    std::mutex m_graphics_frame_mutex;
    bool m_graphics_frame_initialized{};
    u32 m_graphics_frame_length{};
    u32 m_graphics_frame_restart_mode{};
    u32 m_graphics_frame_timeslice_mode{};
    std::vector<std::weak_ptr<IGpuSession>> m_gpu_sessions;
    // libounce GSV 906/903: one decoder creator lease per root initialization.
    // Closing the MOVE session does not release root policy state; 903 does.
    std::weak_ptr<IGraphicsVideoDecoderSession> m_video_decoder_creator;
    bool m_video_decoder_access_held{};
    // TIPC 1 donates a real process-owned work buffer. Keep the kernel owner
    // alive so TIPC 498 can report the exact donated capacity without
    // pretending the HLE backend consumed storage it never suballocated.
    Kernel::KTransferMemory* m_bootstrap_transfer_memory{};
    u64 m_bootstrap_transfer_memory_size{};
    // TIPC 1402: an active INvDrv2User child is exclusive per GSV session.
    std::weak_ptr<Nvidia::NVDRV> m_nvsrv_session;
    // Capacity belongs exclusively to the live 1401 child; a 1402 child
    // has no donation. The weak child guards access after destruction.
    u64 m_nvsrv_transfer_memory_size{};
    // Shared because CoreTiming callbacks keep only weak references; shutdown
    // can therefore disarm polling before the last callback releases state.
    std::shared_ptr<NativeSyncptState> m_syncpt;
    std::weak_ptr<ServiceFrameworkBase> m_syncpt_session;
    std::mutex m_native_memory_mutex;
    GraphicsSupervisorProtocol::NativeMemoryLedger m_native_memory;
    struct PendingNativeRelease {
        std::weak_ptr<void> lifetime;
        u64 address{};
        u64 size{};
        bool nvmap_freed{};
    };
    std::map<u32, PendingNativeRelease> m_pending_native_releases;
    std::shared_ptr<Nvidia::Module> m_native_module;
    std::optional<std::size_t> m_native_memory_session;
    // A throwing final CloseSession may already have consumed the lease.
    // Never retry it or bind into that possibly retired session.
    bool m_native_memory_session_close_failed{};
    // TIPC 113 retains the KTransferMemory itself as the page-stability
    // owner. Unlike TIPC 114 this backing must never receive a second
    // DeviceShared lock or UnlockForDeviceAddressSpace on destruction.
    std::map<u32, Kernel::KTransferMemory*> m_native_transfer_backings;
    NativeImageLedger m_native_images;
    NativeVideoPoolLedger m_video_pools;
    // One guest-visible ID sequence across native 429 and video-pool 911.
    // A u64 counter detects wrap rather than silently reusing an old ID.
    u64 m_next_image_id{1};
    struct VideoImageMapping {
        std::shared_ptr<Nvidia::Devices::nvhost_as_gpu> address_space;
        u64 address{};
        u64 size{};
        u32 references{};
    };
    // Key: (registered address-space FD, video/429 native image ID).
    // Both families use the same real MapNativeImage/UnmapNative4K ledger.
    std::map<std::pair<u32, u32>, VideoImageMapping> m_video_mappings;
    // child NVMap handle -> pinned, internally duplicated parent NVMap handle
    std::map<u32, u32> m_native_parents;
};
} // namespace Service::AM
