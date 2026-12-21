#include "diagnostics.h"
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <atomic>
#include <cstdio>
#include <functional>
#include <memory>
#include <unordered_map>
#include <utility>

#include "core/game_settings.h"
#include "audio_core/audio_core.h"
#include "common/fs/fs.h"
#include "common/logging.h"
#include "common/adpf.h"
#include "common/settings.h"
#include "common/settings_enums.h"
#include "common/string_util.h"
#include "core/arm/exclusive_monitor.h"
#include "core/core.h"

#include "core/launch_timestamp_cache.h"
#include "core/core_timing.h"
#include "core/cpu_manager.h"
#include "core/debugger/debugger.h"
#include "core/device_memory.h"
#include "core/file_sys/card_image.h"
#include "core/file_sys/content_archive.h"
#include "core/file_sys/fs_filesystem.h"
#include "core/file_sys/submission_package.h"
#include "core/file_sys/xts_archive.h"
#include "core/file_sys/patch_manager.h"
#include "core/file_sys/program_metadata.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/romfs_factory.h"
#include "core/file_sys/savedata_factory.h"
#include "core/file_sys/vfs/vfs_concat.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/gpu_dirty_memory_manager.h"
#include "core/hle/kernel/k_memory_manager.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_resource_limit.h"
#include "core/hle/kernel/k_scheduler.h"
#include "core/hle/kernel/kernel.h"
#include "core/hle/kernel/physical_core.h"
#include "core/hle/service/acc/profile_manager.h"
#include "core/hle/service/am/applet_manager.h"
#include "core/hle/service/am/frontend/applets.h"
#include "core/hle/service/am/process_creation.h"
#include "core/hle/service/apm/apm_controller.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "core/hle/service/glue/glue_manager.h"
#include "core/hle/service/glue/time/static.h"
#include "core/hle/service/psc/time/static.h"
#include "core/hle/service/psc/time/steady_clock.h"
#include "core/hle/service/psc/time/system_clock.h"
#include "core/hle/service/psc/time/time_zone_service.h"
#include "core/hle/service/service.h"
#include "core/hle/service/services.h"
#include "core/hle/service/set/system_settings_server.h"
#include "core/hle/service/sm/sm.h"
#include "core/internal_network/network.h"
#include "core/loader/loader.h"
#include "core/loader/nca.h"
#include "core/loader/nro.h"
#include "core/loader/nx.h"
#include "core/loader/ns2_svc_trace.h"
#include "nup_v1_native_vfs.h"
#include "nup_v1_native_content.h"
#include "core/memory.h"
#include "core/memory/cheat_engine.h"
#include "core/perf_stats.h"
#include "core/reporter.h"
#include "core/tools/freezer.h"
#include "core/tools/renderdoc.h"
#include "hid_core/hid_core.h"
#include "network/network.h"
#include "video_core/host1x/host1x.h"
#include "video_core/renderer_base.h"
#include "video_core/video_core.h"

namespace Core {

FileSys::VirtualFile GetGameFileFromPath(const FileSys::VirtualFilesystem& vfs,
                                         const std::string& path) {
    // To account for split 00+01+etc files.
    std::string dir_name;
    std::string filename;
    Common::SplitPath(path, &dir_name, &filename, nullptr);

    if (filename == "00") {
        const auto dir = vfs->OpenDirectory(dir_name, FileSys::OpenMode::Read);
        std::vector<FileSys::VirtualFile> concat;

        for (u32 i = 0; i < 0x10; ++i) {
            const auto file_name = fmt::format("{:02X}", i);
            auto next = dir->GetFile(file_name);

            if (next != nullptr) {
                concat.push_back(std::move(next));
            } else {
                next = dir->GetFile(file_name);

                if (next == nullptr) {
                    break;
                }

                concat.push_back(std::move(next));
            }
        }

        return FileSys::ConcatenatedVfsFile::MakeConcatenatedFile(dir->GetName(),
                                                                  std::move(concat));
    }

    if (Common::FS::IsDir(path)) {
        return vfs->OpenFile(path + "/main", FileSys::OpenMode::Read);
    }

    return vfs->OpenFile(path, FileSys::OpenMode::Read);
}

namespace {
// Select NS2 guest memory BEFORE InitializeKernel, using only decrypted
// program NPDM. This must cover NSP/XCI/NCA as well as extracted ExeFS:
// detecting a container's filename alone would misclassify NS1 games.
[[nodiscard]] bool IsSwitch2LaunchProgram(const FileSys::VirtualFile& file,
                                          const FileSys::VirtualFile& direct_extracted_npdm,
                                          u64 program_id, std::size_t program_index,
                                          const std::function<FileSys::VirtualDir(u64, FileSys::VirtualDir)>&
                                              patch_exefs = {},
                                          const FileSys::ContentProvider* content_provider = nullptr) {
    if (!file) {
        LOG_INFO(Core, "EDEN_NS2_PREKERNEL_PROBE file=0 directory=0 extracted_npdm=0");
        return false;
    }
    const auto check_npdm = [&](const FileSys::VirtualFile& npdm,
                                const FileSys::VirtualDir& exefs = {}) {
        if (!npdm) return false;
        FileSys::ProgramMetadata metadata;
        auto status = metadata.Load(npdm);
        // Generation selection happens before kernel/device-memory creation.
        // ProgramMetadata marks Switch 2 as soon as the extended ACID body is
        // safely identified; later ACI/FAC/KAC validation still belongs to the
        // real loader and must remain fail-closed there. Requiring full NPDM
        // success here can silently select the 4 GiB NS1 layout for a genuine
        // NS2 program, causing a monolithic PS5 backing allocation before the
        // loader gets a chance to report the actual metadata error.
        bool switch2 = metadata.IsSwitch2();
        // Only NCA-backed launches use PatchExeFS in their actual loader.
        // Classify their effective metadata before selecting guest memory.
        if (status == Loader::ResultStatus::Success && exefs && patch_exefs) {
            const auto effective = patch_exefs(metadata.GetTitleID(), exefs);
            const auto effective_npdm = effective ? effective->GetFile("main.npdm") : nullptr;
            if (effective_npdm && effective_npdm != npdm) {
                status = metadata.Reload(effective_npdm);
                switch2 = status == Loader::ResultStatus::Success
                    ? metadata.IsSwitch2() : switch2 || metadata.IsSwitch2();
            }
        }
        LOG_INFO(Core, "EDEN_NS2_PREKERNEL_NPDM status={} switch2={}",
                 static_cast<unsigned>(status), int(switch2));
        return switch2;
    };
    // Extracted ExeFS is launched from a directory path. Resolve its NPDM
    // directly from that directory before relying on VirtualFile parent
    // ownership: RealVFS/adapter wrappers may hand back a bootable "main"
    // whose containing-directory link is not preserved. This is generation
    // detection only; the real loader still performs full metadata admission.
    if (direct_extracted_npdm) {
        LOG_INFO(Core,
                 "EDEN_NS2_PREKERNEL_PROBE file={} directory=1 extracted_npdm=1 direct=1",
                 int(bool(file)));
        return check_npdm(direct_extracted_npdm);
    }
    const auto check_program_nca = [&](const auto& program) {
        if (!program || program->GetStatus() != Loader::ResultStatus::Success)
            return false;
        const auto exefs = content_provider
            ? Loader::AppLoader_NCA::ResolveProgramExeFS(*program, *content_provider)
            : program->GetExeFS();
        return check_npdm(exefs ? exefs->GetFile("main.npdm") : nullptr, exefs);
    };
    try {
        // NROs declare the platform in MOD0, not a neighbouring NPDM.
        if (Loader::AppLoader_NRO::IdentifyType(file) == Loader::FileType::NRO) {
            return Loader::AppLoader_NRO::IsSwitch2Nro(file);
        }
        // Retain the existing extracted ExeFS path for both generations.
        const auto directory = file->GetName() == "main"
            ? file->GetContainingDirectory() : FileSys::VirtualDir{};
        const auto extracted = directory ? directory->GetFile("main.npdm") : nullptr;
        // Log once per boot without filenames, keys or untrusted NPDM bytes.
        // The later effective loader may see a different patched ExeFS.
        LOG_INFO(Core,
                 "EDEN_NS2_PREKERNEL_PROBE file=1 directory={} extracted_npdm={}",
                 int(bool(directory)), int(bool(extracted)));
        if (extracted && Loader::IdentifyFile(file) == Loader::FileType::DeconstructedRomDirectory)
            return check_npdm(extracted);
        // NUP is a first-class NS1/NS2 container, but IdentifyFile() in the
        // pinned vendor loader does not know it. The NUP bridge is selected
        // by the native CMake graph and validates the same effective ExeFS.
        // Probe its bounded main.npdm BEFORE allocating guest kernel memory,
        // rather than silently using the smaller NS1 layout for an NS2 title.
        if (Eden::NupV1::Native::HasNupV1Header(file)) {
            const auto mount = Eden::NupV1::Native::Mount::Open(file);
            const auto exefs = mount
                ? Eden::NupV1::Native::ContentSet(mount).ExeFS()
                : FileSys::VirtualDir{};
            const auto npdm = exefs ? exefs->GetFile("main.npdm") : nullptr;
            constexpr std::size_t MaxNupNpdmBytes = 4U * 1024U * 1024U;
            return npdm && npdm->GetSize() > 0 &&
                   npdm->GetSize() <= MaxNupNpdmBytes && check_npdm(npdm);
        }
        // NX carries the program platform in the verified catalog; select the
        // matching NS2 guest layout before allocating any process memory.
        if (Loader::AppLoader_NX::IdentifyType(file) == Loader::FileType::NX) {
            const auto nx_program = Loader::AppLoader_NX::ReadProgramPlatform(file, program_id);
            return nx_program && nx_program->platform == 2;
        }
        switch (Loader::IdentifyFile(file)) {
        case Loader::FileType::XCI: {
            FileSys::XCI xci{file, program_id, program_index};
            if (xci.GetStatus() != Loader::ResultStatus::Success) return false;
            const auto secure = xci.GetSecurePartitionNSP();
            return secure && secure->GetStatus() == Loader::ResultStatus::Success &&
                   check_program_nca(secure->GetNCA(
                       xci.GetProgramTitleID(), FileSys::ContentRecordType::Program));
        }
        case Loader::FileType::NSP: {
            FileSys::NSP nsp{file, program_id, program_index};
            if (nsp.GetStatus() != Loader::ResultStatus::Success) return false;
            if (nsp.IsExtractedType()) {
                const auto exefs = nsp.GetExeFS();
                return check_npdm(exefs ? exefs->GetFile("main.npdm") : nullptr);
            }
            return check_program_nca(nsp.GetNCA(
                nsp.GetProgramTitleID(), FileSys::ContentRecordType::Program));
        }
        case Loader::FileType::NCA:
            return check_program_nca(std::make_shared<FileSys::NCA>(file));
        case Loader::FileType::NAX: {
            const FileSys::NAX nax{file};
            if (nax.GetStatus() != Loader::ResultStatus::Success) return false;
            return check_program_nca(nax.AsNCA());
        }
        default:
            return false;
        }
    } catch (const std::exception&) {
        // Absent keys, damaged archives or a failed metadata read must not
        // select a 12 GiB guest layout based on an unverified container.
        return false;
    }
}
} // namespace

struct System::Impl {
    explicit Impl(System& system)
        : kernel{system}, fs_controller{system}, hid_core{kernel}, cpu_manager{system},
          reporter{system}, applet_manager{system}, frontend_applets{system}, profile_manager{} {}

    void Initialize(System& system) {
        device_memory.emplace();

        is_multicore = Settings::values.use_multi_core.GetValue();
        initialized_memory_layout = Settings::values.memory_layout_mode.GetValue();

        core_timing.SetMulticore(is_multicore);
        core_timing.Initialize([&system]() { system.RegisterHostThread(); });

        // Create a default fs if one doesn't already exist.
        if (virtual_filesystem == nullptr) {
            virtual_filesystem = std::make_shared<FileSys::RealVfsFilesystem>();
        }
        if (content_provider == nullptr) {
            content_provider = std::make_unique<FileSys::ContentProviderUnion>();
        }

        // Create default implementations of applets if one is not provided.
        frontend_applets.SetDefaultAppletsIfMissing();

        auto const is_async_gpu = Settings::values.use_asynchronous_gpu_emulation.GetValue();

        kernel.SetMulticore(is_multicore);
        cpu_manager.SetMulticore(is_multicore);
        cpu_manager.SetAsyncGpu(is_async_gpu);
    }

    void ReinitializeIfNecessary(System& system) {
        const bool must_reinitialize =
            !device_memory.has_value() ||
            is_multicore != Settings::values.use_multi_core.GetValue() ||
            initialized_memory_layout != Settings::values.memory_layout_mode.GetValue();

        if (!must_reinitialize) {
            return;
        }

        LOG_DEBUG(Kernel, "Re-initializing");

        is_multicore = Settings::values.use_multi_core.GetValue();
        initialized_memory_layout = Settings::values.memory_layout_mode.GetValue();

        Initialize(system);
    }

    void RefreshTime(System& system) {
        if (!system.IsPoweredOn()) {
            return;
        }

        auto settings_service =
            system.ServiceManager().GetService<Service::Set::ISystemSettingsServer>("set:sys",
                                                                                    true);
        auto static_service_a =
            system.ServiceManager().GetService<Service::Glue::Time::StaticService>("time:a", true);

        auto static_service_s =
            system.ServiceManager().GetService<Service::PSC::Time::StaticService>("time:s", true);

        std::shared_ptr<Service::PSC::Time::SystemClock> user_clock;
        static_service_a->GetStandardUserSystemClock(&user_clock);

        std::shared_ptr<Service::PSC::Time::SystemClock> local_clock;
        static_service_a->GetStandardLocalSystemClock(&local_clock);

        std::shared_ptr<Service::PSC::Time::SystemClock> network_clock;
        static_service_s->GetStandardNetworkSystemClock(&network_clock);

        std::shared_ptr<Service::Glue::Time::TimeZoneService> timezone_service;
        static_service_a->GetTimeZoneService(&timezone_service);

        Service::PSC::Time::LocationName name{};
        auto new_name = Settings::GetTimeZoneString(Settings::values.time_zone_index.GetValue());
        std::memcpy(name.data(), new_name.data(), (std::min)(name.size(), new_name.size()));

        timezone_service->SetDeviceLocationName(name);

        u64 time_offset = 0;
        if (Settings::values.custom_rtc_enabled) {
            time_offset = Settings::values.custom_rtc_offset.GetValue();
        }

        const auto posix_time = std::chrono::system_clock::now().time_since_epoch();
        const u64 current_time =
            +std::chrono::duration_cast<std::chrono::seconds>(posix_time).count();
        const u64 new_time = current_time + time_offset;

        Service::PSC::Time::SystemClockContext context{};
        settings_service->SetUserSystemClockContext(context);
        user_clock->SetCurrentTime(new_time);

        local_clock->SetCurrentTime(new_time);

        network_clock->GetSystemClockContext(&context);
        settings_service->SetNetworkSystemClockContext(context);
        network_clock->SetCurrentTime(new_time);
    }

    void Run() {
        std::unique_lock<std::mutex> lk(suspend_guard);

        kernel.SuspendEmulation(false);
        core_timing.SyncPause(false);
        is_paused.store(false, std::memory_order_relaxed);
    }

    void Pause() {
        std::unique_lock<std::mutex> lk(suspend_guard);

        core_timing.SyncPause(true);
        kernel.SuspendEmulation(true);
        ::Eden::ReportStep("shutdown", "Completed kernel.SuspendEmulation(true)");
        is_paused.store(true, std::memory_order_relaxed);
    }

    bool IsPaused() const {
        return is_paused.load(std::memory_order_relaxed);
    }

    std::unique_lock<std::mutex> StallApplication() {
        std::unique_lock<std::mutex> lk(suspend_guard);
        // Under the lock, as the un-stall decides: once shutdown has requested its stop, a stall
        // neither suspends nor pauses. Shutdown has suspended the guest and resumed core timing
        // already, or will once it gets the lock, and a pause made after that would never be
        // undone (core timing would stay paused through the teardown).
        if (stop_event.stop_requested()) {
            return lk;
        }
        kernel.SuspendEmulation(true);
        ::Eden::ReportStep("shutdown", "Completed kernel.SuspendEmulation(true)");
        core_timing.SyncPause(true);
        return lk;
    }

    void UnstallApplication() {
        // Under suspend_guard (the stall's lock, still held). Once shutdown has requested its
        // stop, the guest stays suspended: shutdown suspends it itself and must find it so.
        // IsShuttingDown would be too early: Qt sets it seconds before the teardown starts.
        if (Core::ResumesAfterStall(IsPaused(), stop_event.stop_requested())) {
            core_timing.SyncPause(false);
            kernel.SuspendEmulation(false);
        }
    }

    void NotifyNVDECChannelOpen(u64 process_id) {
        std::scoped_lock lock{nvdec_active_mutex};
        ++nvdec_active_channels[process_id];
    }

    void NotifyNVDECChannelClose(u64 process_id) {
        std::scoped_lock lock{nvdec_active_mutex};
        const auto it = nvdec_active_channels.find(process_id);
        if (it == nvdec_active_channels.end()) {
            return;
        }
        if (--it->second == 0) {
            nvdec_active_channels.erase(it);
        }
    }

    bool GetNVDECActive() {
        std::scoped_lock lock{nvdec_active_mutex};
        return !nvdec_active_channels.empty();
    }

    bool IsNVDECActiveForProcess(u64 process_id) {
        std::scoped_lock lock{nvdec_active_mutex};
        return nvdec_active_channels.contains(process_id);
    }

    void InitializeDebugger(System& system, u16 port) {
        debugger.emplace(system, port);
    }

    void InitializeKernel(System& system) {
        LOG_DEBUG(Core, "initialized OK");

        // Setting changes may require a full system reinitialization (e.g., disabling multicore).
        ReinitializeIfNecessary(system);
        kernel.Initialize();
    }

    SystemResultStatus SetupForApplicationProcess(System& system, Frontend::EmuWindow& emu_window) {
        host1x_core.emplace(system);
        VideoCore::CreateGPU(gpu_core, emu_window, system);
        if (!gpu_core)
            return SystemResultStatus::ErrorVideoCore;

        audio_core.emplace(system);

        service_manager = std::make_shared<Service::SM::ServiceManager>(kernel);
        services.emplace(service_manager, system, stop_event.get_token());

        is_powered_on = true;
        exit_locked = false;
        exit_requested = false;

        if (Settings::values.enable_renderdoc_hotkey) {
            renderdoc_api.emplace();
        }

        LOG_DEBUG(Core, "Initialized OK");

        return SystemResultStatus::Success;
    }

    SystemResultStatus Load(System& system, Frontend::EmuWindow& emu_window, const std::string& filepath, Service::AM::FrontendAppletParameters& params) {
        // ExeFS registers a real NS2 KProcess *after* loading its code.
        // Invalidate the old PID before starting this title: a fresh guest
        // kernel may reuse its numeric identity for a Switch 1 process.
        Eden::NS2::SvcTrace::ResetForTitle();
        // Resolve the NPDM before kernel initialization, never from a title
        // string. NS2 may temporarily require a 12 GiB guest layout, but that
        // override must not survive a subsequent NS1 launch in the same app.
        FileSys::VirtualFile direct_extracted_npdm;
        if (virtual_filesystem) {
            std::string launch_dir;
            std::string launch_filename;
            Common::SplitPath(filepath, &launch_dir, &launch_filename, nullptr);
            // The PS5 library selects loose ExeFS by its regular file
            // ".../exefs/main", not by the directory itself. Resolve main.npdm
            // from that exact VFS parent before kernel/device-memory creation.
            // Keep directory launches for desktop/developer callers too.
            const std::string npdm_dir =
                launch_filename == "main" ? launch_dir :
                Common::FS::IsDir(filepath) ? filepath : std::string{};
            if (!npdm_dir.empty()) {
                const auto exefs_dir =
                    virtual_filesystem->OpenDirectory(npdm_dir, FileSys::OpenMode::Read);
                direct_extracted_npdm =
                    exefs_dir ? exefs_dir->GetFile("main.npdm") : FileSys::VirtualFile{};
            }
        }
        const bool is_ns2_program =
            virtual_filesystem && IsSwitch2LaunchProgram(
                                      GetGameFileFromPath(virtual_filesystem, filepath),
                                      direct_extracted_npdm,
                                      params.program_id, params.program_index,
                                      [&](u64 title_id, FileSys::VirtualDir exefs) {
                                          if (!content_provider) return exefs;
                                          const FileSys::PatchManager patch_manager(
                                              title_id, fs_controller, *content_provider);
                                          return patch_manager.PatchExeFS(std::move(exefs), false);
                                      }, content_provider.get());
        if (is_ns2_program) {
            if (!ns2_memory_layout_override &&
                Settings::values.memory_layout_mode.GetValue() != Settings::MemoryLayout::Memory_12Gb) {
                ns2_previous_layout_global = Settings::values.memory_layout_mode.UsingGlobal();
                ns2_previous_layout = Settings::values.memory_layout_mode.GetValue();
                ns2_memory_layout_override = true;
                LOG_INFO(Core, "NS2 ExeFS: selecting 12 GiB guest layout before kernel initialization");
                Settings::values.memory_layout_mode.SetGlobal(false);
                Settings::values.memory_layout_mode.SetValue(Settings::MemoryLayout::Memory_12Gb);
            }
        } else {
            // Also handle a direct NS2 -> NS1 transition without shutdown.
            RestoreNs2MemoryLayout();
        }
        InitializeKernel(system);

        if (params.applet_type == Service::AM::AppletType::Application) {
            current_application_filepath = filepath;
        }

        const auto file = GetGameFileFromPath(virtual_filesystem, filepath);

        // Create the application process
        Loader::ResultStatus load_result{};
        std::vector<u8> control;
        auto process = Service::AM::CreateApplicationProcess(control, app_loader, load_result, system, file, params.program_id, params.program_index);
        if (load_result != Loader::ResultStatus::Success) {
            LOG_CRITICAL(Core, "Failed to load ROM (Error {})!", load_result);
            process.reset();
            ShutdownMainProcess();
            return SystemResultStatus(u32(SystemResultStatus::ErrorLoader) + u32(load_result));
        }

        if (!app_loader) {
            LOG_CRITICAL(Core, "Failed to obtain loader for {}!", filepath);
            // The kernel was initialized before loader admission. Leaving it
            // alive retains lists into device memory already being destroyed,
            // and can crash during failed-launch teardown or next title.
            // Lichii #1932: the local KProcess must die while its kernel is alive.
            process.reset();
            ShutdownMainProcess();
            return SystemResultStatus::ErrorGetLoader;
        }

        // Standalone ExeFS registers NS2 SVC tracing in its loader; other
        // admitted NS2 containers (NUP/NX/NSP/XCI) do not necessarily use
        // that loader. After a successful load, the KProcess generation comes
        // from the effective NPDM and is authoritative even if the pre-kernel
        // container probe could not classify the launch.
        const bool loaded_is_ns2 = process && process->GetHandle() && process->GetHandle()->IsSwitch2();
        if (loaded_is_ns2 && process->GetProcessId() != 0 &&
            !Eden::NS2::SvcTrace::IsActive(process->GetProcessId())) {
            Eden::NS2::SvcTrace::Register(process->GetProcessId());
        }
#ifdef PS5_NATIVE
        // Provenance for the actual loaded KProcess, including NUP.
        std::fprintf(stderr,
                     "EDEN_NS2_PROCESS_TRACE pid=%llu classified=%u active=%u\n",
                     static_cast<unsigned long long>(process ? process->GetProcessId() : 0),
                     static_cast<unsigned>(loaded_is_ns2),
                     static_cast<unsigned>(process &&
                         Eden::NS2::SvcTrace::IsActive(process->GetProcessId())));
#endif

        if (app_loader->ReadProgramId(params.program_id) != Loader::ResultStatus::Success) {
            LOG_ERROR(Core, "Failed to find program id for ROM!");
        }

        std::string name = "Unknown program";
        if (app_loader->ReadTitle(name) != Loader::ResultStatus::Success) {
            LOG_ERROR(Core, "Failed to read title for ROM!");
        }

        LOG_INFO(Core, "Loading {} ({:016X}) ...", name, params.program_id);

        // Expose program id to dump sites and other global readers.
        Settings::SetCurrentProgramID(params.program_id);

        // Track launch time for frontend launches
        LaunchTimestampCache::SaveLaunchTimestamp(params.program_id);

        // Make the process created be the application
        kernel.SetApplicationProcess(process->GetHandle());

        // Set up the rest of the system.
        SystemResultStatus init_result{SetupForApplicationProcess(system, emu_window)};
        if (init_result != SystemResultStatus::Success) {
            LOG_CRITICAL(Core, "Failed to initialize system (Error {})!", int(init_result));
            process.reset();
            ShutdownMainProcess();
            return init_result;
        }
        // Waiting for GPU before initializing CPU
        cpu_manager.Initialize();

        // Initialize cheat engine
        if (cheat_engine) {
            cheat_engine->Initialize();
        }

        // Register with applet manager
        // All threads are started, begin main process execution, now that we're in the clear
        applet_manager.CreateAndInsertByFrontendAppletParameters(std::move(process), params);

        if (Settings::values.gamecard_inserted) {
            if (Settings::values.gamecard_current_game) {
                fs_controller.SetGameCard(GetGameFileFromPath(virtual_filesystem, filepath));
            } else if (!Settings::values.gamecard_path.GetValue().empty()) {
                const auto& gamecard_path = Settings::values.gamecard_path.GetValue();
                fs_controller.SetGameCard(GetGameFileFromPath(virtual_filesystem, gamecard_path));
            }
        }

        perf_stats.emplace(params.program_id);
        // Reset counters and set time origin to current frame
        GetAndResetPerfStats();
        perf_stats->BeginSystemFrame();

        const FileSys::PatchManager pm(params.program_id, system.GetFileSystemController(), system.GetContentProvider());
        auto const metadata = pm.GetControlMetadata();
        std::string title_version = metadata.first != nullptr ? metadata.first->GetVersionString() : "";

        GameSettings::LoadOverrides(params.program_id, gpu_core->Renderer());
        if (auto room_member = Network::GetRoomMember().lock()) {
            Network::GameInfo game_info;
            game_info.name = name;
            game_info.id = params.program_id;
            game_info.version = title_version;
            room_member->SendGameInfo(game_info);
        }
        return SystemResultStatus::Success;
    }

    void RestoreNs2MemoryLayout() {
        if (!ns2_memory_layout_override)
            return;
        auto& layout = Settings::values.memory_layout_mode;
        // Restore both the previous value and whether it was global/custom.
        // Never alter a user-configured NS1 layout as a side effect of NS2.
        layout.SetGlobal(false);
        layout.SetValue(ns2_previous_layout);
        layout.SetGlobal(ns2_previous_layout_global);
        ns2_memory_layout_override = false;
    }

    void ShutdownMainProcess() {
        SetShuttingDown(true);
        Common::ADPF::Shutdown();

        // Reset per-game flags
        Settings::values.use_squashed_iterated_blend = false;

        // Lichii #1952: the cheat VM runs on CoreTiming. Stop it before
        // SyncPause(false), guest suspension, or service/process teardown.
        // Its destructor unschedules the timer event and joins an active run.
        cheat_engine.reset();

        is_powered_on = false;
        exit_locked = false;
        exit_requested = false;
        if (gpu_core)
            gpu_core->NotifyShutdown();
        ::Eden::ReportStep("shutdown", "Completed gpu_core->NotifyShutdown()");

        if (audio_core) audio_core->Shutdown();
        ::Eden::ReportStep("shutdown", "Completed if (audio_core) audio_core->Shutdown()");
        stop_event.request_stop();
        // An escalated nvdrv wait (IocCtrlEventWait) holds suspend_guard while it waits with the
        // guest stalled, and the stop just requested ends it. Taking the lock waits until its
        // UnstallApplication has run: that one saw the stop and left the guest suspended, or
        // resumed it before the stop, and SuspendEmulation below suspends it again. A stall
        // starting from now on sees the stop and does not wait. So no un-stall resumes the guest
        // after this point.
        {
            std::scoped_lock lk{suspend_guard};
        }
        core_timing.SyncPause(false);
        Network::CancelPendingSocketOperations();
        kernel.SuspendEmulation(true);
        ::Eden::ReportStep("shutdown", "Completed kernel.SuspendEmulation(true)");
        // Host1x's devices run the lists nvdrv gave them on threads of their own, using what the
        // services own (their sessions' memory mappings, which closing a session unmaps, and their
        // syncpoint actions) and Host1x's memory managers, bound to the GPU's rasterizer. Stop
        // them before CloseServices destroys the per-session nvdrv handlers (nvdrv:a's), and
        // before the services and the GPU go away. The guest no longer runs; a request a service
        // thread is still serving finds the devices stopped (StartDevice starts nothing now).
        if (host1x_core) {
            host1x_core->StopDevices();
        }
        // GPU::Impl owns the Vulkan worker, scheduler, channel states and
        // renderer; native NVDRV address spaces own the GMMU/NvMap backing
        // those channel states reference. Once guest CPU cores are suspended,
        // join and destroy the GPU BEFORE CloseServices can release the
        // channel's address space. The old order could let the GPU worker or
        // renderer touch already-unpinned guest memory during exit/relaunch.
        // Keep Host1x and the NVDRV containers alive throughout GPU teardown.
        gpu_core.reset();
        ::Eden::ReportStep("shutdown", "Completed gpu_core.reset()");
        if (service_manager) {
            service_manager->Close();
            ::Eden::ReportStep("shutdown", "Completed service_manager.Close()");
        }
        kernel.CloseServices();
        ::Eden::ReportStep("shutdown", "Completed kernel.CloseServices()");
        // AM may never have taken the frontend-created application if the
        // title was closed while services were still starting. Drop it now,
        // after service loops stopped and before KProcess/kernel teardown.
        applet_manager.DropPendingProcess();
        ::Eden::ReportStep("shutdown", "Completed applet_manager.DropPendingProcess()");
        // SM's factories can keep NVDRV devices alive after their server
        // threads have joined. Drop those strong owners before KProcess
        // retirement, but retain the SM object/ports until ShutdownCores.
        if (service_manager) {
            service_manager->ReleaseRegisteredHandlersForShutdown();
            ::Eden::ReportStep("shutdown", "Completed service_manager.ReleaseRegisteredHandlersForShutdown()");
        }
        // Services owns the audio/VI host jthreads. Join them while their
        // dummy KThreads still have a live kernel/scheduler to Close() into.
        // Server managers have already stopped, so NVDRV owners can release
        // their mappings without racing the destroyed GPU worker.
        services.reset();
        ::Eden::ReportStep("shutdown", "Completed services.reset()");
        kernel.ShutdownCores();
        ::Eden::ReportStep("shutdown", "Completed kernel.ShutdownCores()");
        service_manager.reset();
        fs_controller.Reset();
        core_timing.ClearPendingEvents();
        app_loader.reset();
        audio_core.reset();
        host1x_core.reset();
        perf_stats.reset();
        cpu_manager.Shutdown();
        ::Eden::ReportStep("shutdown", "Completed cpu_manager.Shutdown()");
        debugger.reset();
        {
            // Lichii #1932: these are kernel-owned objects. Destroy them while
            // the kernel still exists; keep queued general-channel bytes for
            // the next kernel/session.
            std::scoped_lock lk{general_channel_mutex};
            general_channel_event.reset();
            general_channel_context.reset();
        }
        kernel.Shutdown();
        ::Eden::ReportStep("shutdown", "Completed kernel.Shutdown()");
        // No guest process survives the old kernel, including a failed load.
        Eden::NS2::SvcTrace::ResetForTitle();
        RestoreNs2MemoryLayout();
        stop_event = {};
        Network::RestartSocketOperations();

        if (auto room_member = Network::GetRoomMember().lock()) {
            Network::GameInfo game_info{};
            room_member->SendGameInfo(game_info);
        }

        // Reset all glue registrations
        arp_manager.ResetAll();

        LOG_DEBUG(Core, "Shutdown OK");
    }

    bool IsShuttingDown() const {
        return is_shutting_down;
    }

    void SetShuttingDown(bool shutting_down) {
        is_shutting_down = shutting_down;
    }

    Loader::ResultStatus GetGameName(std::string& out) const {
        return app_loader ? app_loader->ReadTitle(out) : Loader::ResultStatus::ErrorNotInitialized;
    }

    PerfStatsResults GetAndResetPerfStats() {
        return perf_stats->GetAndResetStats(core_timing.GetGlobalTimeUs());
    }

    Timing::CoreTiming core_timing;
    std::optional<Core::DeviceMemory> device_memory;
    Kernel::KernelCore kernel;
    /// RealVfsFilesystem instance
    FileSys::VirtualFilesystem virtual_filesystem;
    Service::FileSystem::FileSystemController fs_controller;
    Core::HID::HIDCore hid_core;
    CpuManager cpu_manager;
    Reporter reporter;
    /// Applets
    Service::AM::AppletManager applet_manager;
    Service::AM::Frontend::FrontendAppletHolder frontend_applets;
    /// APM (Performance) services
    Service::APM::Controller apm_controller{core_timing};
    /// Service State
    Service::Glue::ARPManager arp_manager;
    Service::Account::ProfileManager profile_manager;
    /// Network instance
    Network::NetworkInstance network_instance;
    Core::SpeedLimiter speed_limiter;
    ExecuteProgramCallback execute_program_callback;
    ExitCallback exit_callback;
    ApplicationChangedCallback application_changed_callback;

    std::optional<Service::Services> services;
    std::optional<Core::Debugger> debugger;
    std::optional<Service::KernelHelpers::ServiceContext> general_channel_context;
    std::optional<Service::Event> general_channel_event;
    std::optional<Core::PerfStats> perf_stats;
    std::optional<Tegra::Host1x::Host1x> host1x_core;
    std::optional<AudioCore::AudioCore> audio_core;
    std::optional<Memory::CheatEngine> cheat_engine;
    std::optional<Tools::Freezer> memory_freezer;
    std::optional<Tools::RenderdocAPI> renderdoc_api;
    std::optional<Tegra::GPU> gpu_core;

    std::array<Core::GPUDirtyMemoryManager, Core::Hardware::NUM_CPU_CORES> gpu_dirty_memory_managers;
    std::vector<std::vector<u8>> user_channel;
    std::vector<std::vector<u8>> general_channel;

    std::array<u64, Core::Hardware::NUM_CPU_CORES> dynarmic_ticks{};
    std::array<u8, 0x20> build_id{};

    std::string current_application_filepath;

    /// Service manager
    std::shared_ptr<Service::SM::ServiceManager> service_manager;
    /// ContentProviderUnion instance
    std::unique_ptr<FileSys::ContentProviderUnion> content_provider;
    /// AppLoader used to load the current executing application
    std::unique_ptr<Loader::AppLoader> app_loader;
    std::stop_source stop_event;

    mutable std::mutex suspend_guard;
    std::mutex general_channel_mutex;
    std::mutex nvdec_active_mutex;
    std::unordered_map<u64, u32> nvdec_active_channels;
    std::atomic_bool is_paused{};
    std::atomic_bool is_shutting_down{};
    std::atomic_bool is_powered_on{};
    bool is_multicore : 1 = false;
    Settings::MemoryLayout initialized_memory_layout{Settings::MemoryLayout::Memory_4Gb};
    Settings::MemoryLayout ns2_previous_layout{Settings::MemoryLayout::Memory_4Gb};
    bool ns2_previous_layout_global{true};
    bool ns2_memory_layout_override{};
    bool exit_locked : 1 = false;
    bool exit_requested : 1 = false;

    void EnsureGeneralChannelInitialized(System& system) {
        if (!general_channel_event) {
            general_channel_context.emplace(system, "GeneralChannel");
            general_channel_event.emplace(*general_channel_context);
            if (!general_channel.empty()) {
                general_channel_event->Signal(kernel);
            }
        }
    }
};

System::System() : impl{std::make_unique<Impl>(*this)} {}

System::~System() = default;

CpuManager& System::GetCpuManager() {
    return impl->cpu_manager;
}

const CpuManager& System::GetCpuManager() const {
    return impl->cpu_manager;
}

void System::Initialize() {
    impl->Initialize(*this);
}

void System::Run() {
    impl->Run();
}

void System::Pause() {
    impl->Pause();
}

bool System::IsPaused() const {
    return impl->IsPaused();
}

void System::ShutdownMainProcess() {
    impl->ShutdownMainProcess();
}

bool System::IsShuttingDown() const {
    return impl->IsShuttingDown();
}

void System::SetShuttingDown(bool shutting_down) {
    impl->SetShuttingDown(shutting_down);
}

void System::DetachDebugger() {
    if (impl->debugger) {
        impl->debugger->NotifyShutdown();
    }
}

std::unique_lock<std::mutex> System::StallApplication() {
    return impl->StallApplication();
}

void System::UnstallApplication() {
    impl->UnstallApplication();
}

std::stop_token System::StopToken() const {
    return impl->stop_event.get_token();
}

void System::NotifyNVDECChannelOpen(u64 process_id) {
    impl->NotifyNVDECChannelOpen(process_id);
}

void System::NotifyNVDECChannelClose(u64 process_id) {
    impl->NotifyNVDECChannelClose(process_id);
}

bool System::GetNVDECActive() {
    return impl->GetNVDECActive();
}

bool System::IsNVDECActiveForProcess(u64 process_id) {
    return impl->IsNVDECActiveForProcess(process_id);
}

void System::InitializeDebugger() {
    impl->InitializeDebugger(*this, Settings::values.gdbstub_port.GetValue());
}

SystemResultStatus System::Load(Frontend::EmuWindow& emu_window, const std::string& filepath,
                                Service::AM::FrontendAppletParameters& params) {
    return impl->Load(*this, emu_window, filepath, params);
}

bool System::IsPoweredOn() const {
    return impl->is_powered_on.load(std::memory_order::relaxed);
}

void System::PrepareReschedule(const u32 core_index) {
    impl->kernel.PrepareReschedule(core_index);
}

size_t System::GetCurrentHostThreadID() const {
    return impl->kernel.GetCurrentHostThreadID();
}

std::span<GPUDirtyMemoryManager> System::GetGPUDirtyMemoryManager() {
    return impl->gpu_dirty_memory_managers;
}

void System::GatherGPUDirtyMemory(std::function<void(PAddr, size_t)>& callback) {
    for (auto& manager : impl->gpu_dirty_memory_managers) {
        manager.Gather(callback);
    }
}

PerfStatsResults System::GetAndResetPerfStats() {
    return impl->GetAndResetPerfStats();
}

Kernel::PhysicalCore& System::CurrentPhysicalCore() {
    return impl->kernel.CurrentPhysicalCore();
}

const Kernel::PhysicalCore& System::CurrentPhysicalCore() const {
    return impl->kernel.CurrentPhysicalCore();
}

/// Gets the global scheduler
Kernel::GlobalSchedulerContext& System::GlobalSchedulerContext() {
    return impl->kernel.GlobalSchedulerContext();
}

/// Gets the global scheduler
const Kernel::GlobalSchedulerContext& System::GlobalSchedulerContext() const {
    return impl->kernel.GlobalSchedulerContext();
}

Kernel::KProcess* System::ApplicationProcess() {
    return impl->kernel.ApplicationProcess();
}

Core::DeviceMemory& System::DeviceMemory() {
    return *impl->device_memory;
}

const Core::DeviceMemory& System::DeviceMemory() const {
    return *impl->device_memory;
}

const Kernel::KProcess* System::ApplicationProcess() const {
    return impl->kernel.ApplicationProcess();
}

Memory::Memory& System::ApplicationMemory() {
    return impl->kernel.ApplicationProcess()->GetMemory();
}

const Core::Memory::Memory& System::ApplicationMemory() const {
    return impl->kernel.ApplicationProcess()->GetMemory();
}

Tegra::GPU& System::GPU() {
    return *impl->gpu_core;
}

const Tegra::GPU& System::GPU() const {
    return *impl->gpu_core;
}

Tegra::Host1x::Host1x& System::Host1x() {
    return *impl->host1x_core;
}

const Tegra::Host1x::Host1x& System::Host1x() const {
    return *impl->host1x_core;
}

VideoCore::RendererBase& System::Renderer() {
    return impl->gpu_core->Renderer();
}

const VideoCore::RendererBase& System::Renderer() const {
    return impl->gpu_core->Renderer();
}

Kernel::KernelCore& System::Kernel() {
    return impl->kernel;
}

const Kernel::KernelCore& System::Kernel() const {
    return impl->kernel;
}

HID::HIDCore& System::HIDCore() {
    return impl->hid_core;
}

const HID::HIDCore& System::HIDCore() const {
    return impl->hid_core;
}

AudioCore::AudioCore& System::AudioCore() {
    return *impl->audio_core;
}

const AudioCore::AudioCore& System::AudioCore() const {
    return *impl->audio_core;
}

Timing::CoreTiming& System::CoreTiming() {
    return impl->core_timing;
}

const Timing::CoreTiming& System::CoreTiming() const {
    return impl->core_timing;
}

Core::PerfStats& System::GetPerfStats() {
    return *impl->perf_stats;
}

const Core::PerfStats& System::GetPerfStats() const {
    return *impl->perf_stats;
}

Core::SpeedLimiter& System::SpeedLimiter() {
    return impl->speed_limiter;
}

const Core::SpeedLimiter& System::SpeedLimiter() const {
    return impl->speed_limiter;
}

u64 System::GetApplicationProcessProgramID() const {
    const auto* const process = impl->kernel.ApplicationProcess();
    return process != nullptr ? process->GetProgramId() : 0;
}

u64 System::GetProgramIdForProcessId(u64 process_id) const {
    auto process = impl->kernel.GetProcessByProcessId(process_id);
    return process.IsNull() ? 0 : process->GetProgramId();
}

u64 System::ResolveCallerProgramId(u64 process_id) const {
    if (const auto program_id = this->GetProgramIdForProcessId(process_id); program_id != 0) {
        return program_id;
    }

    const auto fallback = this->GetApplicationProcessProgramID();
    LOG_WARNING(Core,
                "Could not resolve caller process_id={}, falling back to application {:016X}",
                process_id, fallback);
    return fallback;
}

Loader::ResultStatus System::GetGameName(std::string& out) const {
    return impl->GetGameName(out);
}

Loader::AppLoader& System::GetAppLoader() {
    return *impl->app_loader;
}

const Loader::AppLoader& System::GetAppLoader() const {
    return *impl->app_loader;
}

void System::SetFilesystem(FileSys::VirtualFilesystem vfs) {
    impl->virtual_filesystem = std::move(vfs);
}

FileSys::VirtualFilesystem System::GetFilesystem() const {
    return impl->virtual_filesystem;
}

void System::RegisterCheatList(const std::vector<Memory::CheatEntry>& list,
                               const std::array<u8, 32>& build_id, u64 main_region_begin,
                               u64 main_region_size) {
    impl->cheat_engine.emplace(*this, list, build_id);
    impl->cheat_engine->SetMainMemoryParameters(main_region_begin, main_region_size);
}

void System::SetFrontendAppletSet(Service::AM::Frontend::FrontendAppletSet&& set) {
    impl->frontend_applets.SetFrontendAppletSet(std::move(set));
}

Service::AM::Frontend::FrontendAppletHolder& System::GetFrontendAppletHolder() {
    return impl->frontend_applets;
}

const Service::AM::Frontend::FrontendAppletHolder& System::GetFrontendAppletHolder() const {
    return impl->frontend_applets;
}

Service::AM::AppletManager& System::GetAppletManager() {
    return impl->applet_manager;
}

void System::SetContentProvider(std::unique_ptr<FileSys::ContentProviderUnion> provider) {
    impl->content_provider = std::move(provider);
}

FileSys::ContentProvider& System::GetContentProvider() {
    return *impl->content_provider;
}

const FileSys::ContentProvider& System::GetContentProvider() const {
    return *impl->content_provider;
}

FileSys::ContentProviderUnion& System::GetContentProviderUnion() {
    return *impl->content_provider;
}

const FileSys::ContentProviderUnion& System::GetContentProviderUnion() const {
    return *impl->content_provider;
}

Service::FileSystem::FileSystemController& System::GetFileSystemController() {
    return impl->fs_controller;
}

const Service::FileSystem::FileSystemController& System::GetFileSystemController() const {
    return impl->fs_controller;
}

void System::RegisterContentProvider(FileSys::ContentProviderUnionSlot slot,
                                     FileSys::ContentProvider* provider) {
    impl->content_provider->SetSlot(slot, provider);
}

const Reporter& System::GetReporter() const {
    return impl->reporter;
}

Service::Glue::ARPManager& System::GetARPManager() {
    return impl->arp_manager;
}

const Service::Glue::ARPManager& System::GetARPManager() const {
    return impl->arp_manager;
}

Service::APM::Controller& System::GetAPMController() {
    return impl->apm_controller;
}

const Service::APM::Controller& System::GetAPMController() const {
    return impl->apm_controller;
}

Service::Account::ProfileManager& System::GetProfileManager() {
    return impl->profile_manager;
}

const Service::Account::ProfileManager& System::GetProfileManager() const {
    return impl->profile_manager;
}

void System::SetExitLocked(bool locked) {
    impl->exit_locked = locked;
}

bool System::GetExitLocked() const {
    return impl->exit_locked;
}

void System::SetExitRequested(bool requested) {
    impl->exit_requested = requested;
}

bool System::GetExitRequested() const {
    return impl->exit_requested;
}

void System::SetApplicationProcessBuildID(const CurrentBuildProcessID& id) {
    impl->build_id = id;
}

const System::CurrentBuildProcessID& System::GetApplicationProcessBuildID() const {
    return impl->build_id;
}

Service::SM::ServiceManager& System::ServiceManager() {
    return *impl->service_manager;
}

const Service::SM::ServiceManager& System::ServiceManager() const {
    return *impl->service_manager;
}

void System::RegisterCoreThread(std::size_t id) {
    impl->kernel.RegisterCoreThread(id);
}

void System::RegisterHostThread() {
    impl->kernel.RegisterHostThread();
}

bool System::IsMulticore() const {
    return impl->is_multicore;
}

bool System::DebuggerEnabled() const {
    return Settings::values.use_gdbstub.GetValue();
}

Core::Debugger& System::GetDebugger() {
    return *impl->debugger;
}

const Core::Debugger& System::GetDebugger() const {
    return *impl->debugger;
}

Tools::RenderdocAPI& System::GetRenderdocAPI() {
    return *impl->renderdoc_api;
}

void System::RunServer(std::unique_ptr<Service::ServerManager>&& server_manager) {
    return impl->kernel.RunServer(std::move(server_manager));
}

void System::RegisterExecuteProgramCallback(ExecuteProgramCallback&& callback) {
    impl->execute_program_callback = std::move(callback);
}

void System::ExecuteProgram(std::size_t program_index) {
    if (impl->execute_program_callback) {
        impl->execute_program_callback(program_index);
    } else {
        LOG_CRITICAL(Core, "execute_program_callback must be initialized by the frontend");
    }
}

const std::string& System::GetCurrentApplicationFilePath() const {
    return impl->current_application_filepath;
}

/// @brief Gets a reference to the user channel stack.
/// It is used to transfer data between programs.
std::vector<std::vector<u8>>& System::GetUserChannel() {
    return impl->user_channel;
}

std::vector<std::vector<u8>>& System::GetGeneralChannel() {
    return impl->general_channel;
}

void System::PushGeneralChannelData(std::vector<u8>&& data) {
    std::scoped_lock lk{impl->general_channel_mutex};
    impl->EnsureGeneralChannelInitialized(*this);
    const bool was_empty = impl->general_channel.empty();
    impl->general_channel.push_back(std::move(data));
    if (was_empty) {
        impl->general_channel_event->Signal(impl->kernel);
    }
}

bool System::TryPopGeneralChannel(std::vector<u8>& out_data) {
    std::scoped_lock lk{impl->general_channel_mutex};
    if (impl->general_channel.empty()) {
        return false;
    }
    // A queue can survive a kernel restart while its old Event cannot.
    impl->EnsureGeneralChannelInitialized(*this);
    out_data = std::move(impl->general_channel.back());
    impl->general_channel.pop_back();
    if (impl->general_channel.empty()) {
        impl->general_channel_event->Clear(impl->kernel);
    }
    return true;
}

Service::Event& System::GetGeneralChannelEvent() {
    std::scoped_lock lk{impl->general_channel_mutex};
    impl->EnsureGeneralChannelInitialized(*this);
    return *impl->general_channel_event;
}

void System::RegisterExitCallback(ExitCallback&& callback) {
    impl->exit_callback = std::move(callback);
}

void System::Exit() {
    if (impl->exit_callback) {
        impl->exit_callback();
    } else {
        LOG_CRITICAL(Core, "exit_callback must be initialized by the frontend");
    }
}

void System::RegisterApplicationChangedCallback(ApplicationChangedCallback&& callback) {
    impl->application_changed_callback = std::move(callback);
}

void System::NotifyApplicationChanged(u64 program_id) {
    //LOG_DEBUG(Core, "Running application changed to {:016X}", program_id);

    if (impl->application_changed_callback) {
        impl->application_changed_callback(program_id);
    }
}

void System::ApplySettings() {
    impl->RefreshTime(*this);

    if (IsPoweredOn()) {
        Renderer().RefreshBaseSettings();
    }
}

} // namespace Core
