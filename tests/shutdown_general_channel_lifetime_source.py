#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exact-source proof for Lichii #1932 kernel-object shutdown lifetime."""
from pathlib import Path
import hashlib
from core_standard_ns2_predecessor import reverse_ns2_host_prekernel_port

ROOT = Path(__file__).resolve().parents[1]

# The PS5 Vulkan GPU worker must retire before CloseServices can close NVDRV
# address spaces. The historical #1932/#1952 provenance receipts predate
# this independent GPU/GMMU lifetime fix: undo only its exact source delta
# before comparing the original predecessor SHA.
def remove_native_gpu_teardown_fix(source: str, relative: str) -> str:
    if relative == "encore-active/eden/src/core/core_standard.cpp":
        # Exactly invert the six sealed NS2 pre-kernel changes before the
        # historical shutdown audit; preserve all other runtime assertions.
        source = reverse_ns2_host_prekernel_port(
            source, (ROOT / "encore-active/eden/src/core/core.cpp").read_text())
        assert blob(source) == "66044906df9d92e6152031478a2d8b4e52c23203", relative
        shutdown = source.split("    void ShutdownMainProcess() {", 1)[1].split(
            "\n    bool IsShuttingDown()", 1)[0]
        order = ("cheat_engine.reset();", "kernel.SuspendEmulation(true);",
                 "service_manager->Close();", "kernel.CloseServices();",
                 "services.reset();", "gpu_core.reset();",
                 "service_manager->ReleaseRegisteredHandlersForShutdown();",
                 "kernel.ShutdownCores();", "service_manager.reset();",
                 "host1x_core.reset();")
        positions = [shutdown.index(marker) for marker in order]
        assert positions == sorted(positions), (relative, positions)
        current = "        kernel.SuspendEmulation(true);\n        is_paused.store(true, std::memory_order_relaxed);\n    }\n\n    bool IsPaused() const {\n        return is_paused.load(std::memory_order_relaxed);\n    }\n\n    std::unique_lock<std::mutex> StallApplication() {\n        std::unique_lock<std::mutex> lk(suspend_guard);\n        kernel.SuspendEmulation(true);\n        core_timing.SyncPause(true);\n        return lk;\n    }\n\n    void UnstallApplication() {\n        if (!IsPaused()) {\n            core_timing.SyncPause(false);\n            kernel.SuspendEmulation(false);\n        }\n    }\n\n    void NotifyNVDECChannelOpen(u64 process_id) {\n        std::scoped_lock lock{nvdec_active_mutex};\n        ++nvdec_active_channels[process_id];\n    }\n\n    void NotifyNVDECChannelClose(u64 process_id) {\n        std::scoped_lock lock{nvdec_active_mutex};\n        const auto it = nvdec_active_channels.find(process_id);\n        if (it == nvdec_active_channels.end()) {\n            return;\n        }\n        if (--it->second == 0) {\n            nvdec_active_channels.erase(it);\n        }\n    }\n\n    bool GetNVDECActive() {\n        std::scoped_lock lock{nvdec_active_mutex};\n        return !nvdec_active_channels.empty();\n    }\n\n    bool IsNVDECActiveForProcess(u64 process_id) {\n        std::scoped_lock lock{nvdec_active_mutex};\n        return nvdec_active_channels.contains(process_id);\n    }\n\n    void InitializeDebugger(System& system, u16 port) {\n        debugger.emplace(system, port);\n    }\n\n    void InitializeKernel(System& system) {\n        LOG_DEBUG(Core, \"initialized OK\");\n\n        // Setting changes may require a full system reinitialization (e.g., disabling multicore).\n        ReinitializeIfNecessary(system);\n        kernel.Initialize();\n    }\n\n    SystemResultStatus SetupForApplicationProcess(System& system, Frontend::EmuWindow& emu_window) {\n        host1x_core.emplace(system);\n        VideoCore::CreateGPU(gpu_core, emu_window, system);\n        if (!gpu_core)\n            return SystemResultStatus::ErrorVideoCore;\n\n        audio_core.emplace(system);\n\n        service_manager = std::make_shared<Service::SM::ServiceManager>(kernel);\n        services.emplace(service_manager, system, stop_event.get_token());\n\n        is_powered_on = true;\n        exit_locked = false;\n        exit_requested = false;\n\n        if (Settings::values.enable_renderdoc_hotkey) {\n            renderdoc_api.emplace();\n        }\n\n        LOG_DEBUG(Core, \"Initialized OK\");\n\n        return SystemResultStatus::Success;\n    }\n\n    SystemResultStatus Load(System& system, Frontend::EmuWindow& emu_window, const std::string& filepath, Service::AM::FrontendAppletParameters& params) {\n        InitializeKernel(system);\n\n        if (params.applet_type == Service::AM::AppletType::Application) {\n            current_application_filepath = filepath;\n        }\n\n        const auto file = GetGameFileFromPath(virtual_filesystem, filepath);\n\n        // Create the application process\n        Loader::ResultStatus load_result{};\n        std::vector<u8> control;\n        auto process = Service::AM::CreateApplicationProcess(control, app_loader, load_result, system, file, params.program_id, params.program_index);\n        if (load_result != Loader::ResultStatus::Success) {\n            LOG_CRITICAL(Core, \"Failed to load ROM (Error {})!\", load_result);\n            process.reset();\n            ShutdownMainProcess();\n            return SystemResultStatus(u32(SystemResultStatus::ErrorLoader) + u32(load_result));\n        }\n\n        if (!app_loader) {\n            LOG_CRITICAL(Core, \"Failed to obtain loader for {}!\", filepath);\n            // The kernel was initialized before loader admission. Leaving it\n            // alive retains lists into device memory already being destroyed,\n            // and can crash during failed-launch teardown or next title.\n            // Lichii #1932: the local KProcess must die while its kernel is alive.\n            process.reset();\n            ShutdownMainProcess();\n            return SystemResultStatus::ErrorGetLoader;\n        }\n\n        if (app_loader->ReadProgramId(params.program_id) != Loader::ResultStatus::Success) {\n            LOG_ERROR(Core, \"Failed to find program id for ROM!\");\n        }\n\n        std::string name = \"Unknown program\";\n        if (app_loader->ReadTitle(name) != Loader::ResultStatus::Success) {\n            LOG_ERROR(Core, \"Failed to read title for ROM!\");\n        }\n\n        LOG_INFO(Core, \"Loading {} ({:016X}) ...\", name, params.program_id);\n\n        // Expose program id to dump sites and other global readers.\n        Settings::SetCurrentProgramID(params.program_id);\n\n        // Track launch time for frontend launches\n        LaunchTimestampCache::SaveLaunchTimestamp(params.program_id);\n\n        // Make the process created be the application\n        kernel.SetApplicationProcess(process->GetHandle());\n\n        // Set up the rest of the system.\n        SystemResultStatus init_result{SetupForApplicationProcess(system, emu_window)};\n        if (init_result != SystemResultStatus::Success) {\n            LOG_CRITICAL(Core, \"Failed to initialize system (Error {})!\", int(init_result));\n            process.reset();\n            ShutdownMainProcess();\n            return init_result;\n        }\n        // Waiting for GPU before initializing CPU\n        cpu_manager.Initialize();\n\n        // Initialize cheat engine\n        if (cheat_engine) {\n            cheat_engine->Initialize();\n        }\n\n        // Register with applet manager\n        // All threads are started, begin main process execution, now that we're in the clear\n        applet_manager.CreateAndInsertByFrontendAppletParameters(std::move(process), params);\n\n        if (Settings::values.gamecard_inserted) {\n            if (Settings::values.gamecard_current_game) {\n                fs_controller.SetGameCard(GetGameFileFromPath(virtual_filesystem, filepath));\n            } else if (!Settings::values.gamecard_path.GetValue().empty()) {\n                const auto& gamecard_path = Settings::values.gamecard_path.GetValue();\n                fs_controller.SetGameCard(GetGameFileFromPath(virtual_filesystem, gamecard_path));\n            }\n        }\n\n        perf_stats.emplace(params.program_id);\n        // Reset counters and set time origin to current frame\n        GetAndResetPerfStats();\n        perf_stats->BeginSystemFrame();\n\n        const FileSys::PatchManager pm(params.program_id, system.GetFileSystemController(), system.GetContentProvider());\n        auto const metadata = pm.GetControlMetadata();\n        std::string title_version = metadata.first != nullptr ? metadata.first->GetVersionString() : \"\";\n\n        GameSettings::LoadOverrides(params.program_id, gpu_core->Renderer());\n        if (auto room_member = Network::GetRoomMember().lock()) {\n            Network::GameInfo game_info;\n            game_info.name = name;\n            game_info.id = params.program_id;\n            game_info.version = title_version;\n            room_member->SendGameInfo(game_info);\n        }\n        return SystemResultStatus::Success;\n    }\n\n    void ShutdownMainProcess() {\n        SetShuttingDown(true);\n        Common::ADPF::Shutdown();\n\n        // Reset per-game flags\n        Settings::values.use_squashed_iterated_blend = false;\n\n        // Lichii #1952: the cheat VM runs on CoreTiming. Stop it before\n        // SyncPause(false), guest suspension, or service/process teardown.\n        // Its destructor unschedules the timer event and joins an active run.\n        cheat_engine.reset();\n\n        is_powered_on = false;\n        exit_locked = false;\n        exit_requested = false;\n        if (gpu_core)\n            gpu_core->NotifyShutdown();\n\n        if (audio_core) audio_core->Shutdown();\n        stop_event.request_stop();\n        core_timing.SyncPause(false);\n        Network::CancelPendingSocketOperations();\n        kernel.SuspendEmulation(true);\n        // Keep SM's NVDRV factories (and their Module/Container) alive while\n        // the GPU still holds address-space leases. Stop service producers\n        // first, but release GPU channels before the NVMap owner or KProcess.\n        if (service_manager) service_manager->Close();\n        kernel.CloseServices();\n        services.reset();\n        gpu_core.reset();\n        if (service_manager) service_manager->ReleaseRegisteredHandlersForShutdown();\n        kernel.ShutdownCores();\n        service_manager.reset();\n        fs_controller.Reset();\n        core_timing.ClearPendingEvents();\n        app_loader.reset();\n        audio_core.reset();\n"
        previous = "        kernel.SuspendEmulation(true);\n        is_paused.store(true, std::memory_order_relaxed);\n    }\n\n    bool IsPaused() const {\n        return is_paused.load(std::memory_order_relaxed);\n    }\n\n    std::unique_lock<std::mutex> StallApplication() {\n        std::unique_lock<std::mutex> lk(suspend_guard);\n        kernel.SuspendEmulation(true);\n        core_timing.SyncPause(true);\n        return lk;\n    }\n\n    void UnstallApplication() {\n        if (!IsPaused()) {\n            core_timing.SyncPause(false);\n            kernel.SuspendEmulation(false);\n        }\n    }\n\n    void NotifyNVDECChannelOpen(u64 process_id) {\n        std::scoped_lock lock{nvdec_active_mutex};\n        ++nvdec_active_channels[process_id];\n    }\n\n    void NotifyNVDECChannelClose(u64 process_id) {\n        std::scoped_lock lock{nvdec_active_mutex};\n        const auto it = nvdec_active_channels.find(process_id);\n        if (it == nvdec_active_channels.end()) {\n            return;\n        }\n        if (--it->second == 0) {\n            nvdec_active_channels.erase(it);\n        }\n    }\n\n    bool GetNVDECActive() {\n        std::scoped_lock lock{nvdec_active_mutex};\n        return !nvdec_active_channels.empty();\n    }\n\n    bool IsNVDECActiveForProcess(u64 process_id) {\n        std::scoped_lock lock{nvdec_active_mutex};\n        return nvdec_active_channels.contains(process_id);\n    }\n\n    void InitializeDebugger(System& system, u16 port) {\n        debugger.emplace(system, port);\n    }\n\n    void InitializeKernel(System& system) {\n        LOG_DEBUG(Core, \"initialized OK\");\n\n        // Setting changes may require a full system reinitialization (e.g., disabling multicore).\n        ReinitializeIfNecessary(system);\n        kernel.Initialize();\n    }\n\n    SystemResultStatus SetupForApplicationProcess(System& system, Frontend::EmuWindow& emu_window) {\n        host1x_core.emplace(system);\n        VideoCore::CreateGPU(gpu_core, emu_window, system);\n        if (!gpu_core)\n            return SystemResultStatus::ErrorVideoCore;\n\n        audio_core.emplace(system);\n\n        service_manager = std::make_shared<Service::SM::ServiceManager>(kernel);\n        services.emplace(service_manager, system, stop_event.get_token());\n\n        is_powered_on = true;\n        exit_locked = false;\n        exit_requested = false;\n\n        if (Settings::values.enable_renderdoc_hotkey) {\n            renderdoc_api.emplace();\n        }\n\n        LOG_DEBUG(Core, \"Initialized OK\");\n\n        return SystemResultStatus::Success;\n    }\n\n    SystemResultStatus Load(System& system, Frontend::EmuWindow& emu_window, const std::string& filepath, Service::AM::FrontendAppletParameters& params) {\n        InitializeKernel(system);\n\n        if (params.applet_type == Service::AM::AppletType::Application) {\n            current_application_filepath = filepath;\n        }\n\n        const auto file = GetGameFileFromPath(virtual_filesystem, filepath);\n\n        // Create the application process\n        Loader::ResultStatus load_result{};\n        std::vector<u8> control;\n        auto process = Service::AM::CreateApplicationProcess(control, app_loader, load_result, system, file, params.program_id, params.program_index);\n        if (load_result != Loader::ResultStatus::Success) {\n            LOG_CRITICAL(Core, \"Failed to load ROM (Error {})!\", load_result);\n            process.reset();\n            ShutdownMainProcess();\n            return SystemResultStatus(u32(SystemResultStatus::ErrorLoader) + u32(load_result));\n        }\n\n        if (!app_loader) {\n            LOG_CRITICAL(Core, \"Failed to obtain loader for {}!\", filepath);\n            // The kernel was initialized before loader admission. Leaving it\n            // alive retains lists into device memory already being destroyed,\n            // and can crash during failed-launch teardown or next title.\n            // Lichii #1932: the local KProcess must die while its kernel is alive.\n            process.reset();\n            ShutdownMainProcess();\n            return SystemResultStatus::ErrorGetLoader;\n        }\n\n        if (app_loader->ReadProgramId(params.program_id) != Loader::ResultStatus::Success) {\n            LOG_ERROR(Core, \"Failed to find program id for ROM!\");\n        }\n\n        std::string name = \"Unknown program\";\n        if (app_loader->ReadTitle(name) != Loader::ResultStatus::Success) {\n            LOG_ERROR(Core, \"Failed to read title for ROM!\");\n        }\n\n        LOG_INFO(Core, \"Loading {} ({:016X}) ...\", name, params.program_id);\n\n        // Expose program id to dump sites and other global readers.\n        Settings::SetCurrentProgramID(params.program_id);\n\n        // Track launch time for frontend launches\n        LaunchTimestampCache::SaveLaunchTimestamp(params.program_id);\n\n        // Make the process created be the application\n        kernel.SetApplicationProcess(process->GetHandle());\n\n        // Set up the rest of the system.\n        SystemResultStatus init_result{SetupForApplicationProcess(system, emu_window)};\n        if (init_result != SystemResultStatus::Success) {\n            LOG_CRITICAL(Core, \"Failed to initialize system (Error {})!\", int(init_result));\n            process.reset();\n            ShutdownMainProcess();\n            return init_result;\n        }\n        // Waiting for GPU before initializing CPU\n        cpu_manager.Initialize();\n\n        // Initialize cheat engine\n        if (cheat_engine) {\n            cheat_engine->Initialize();\n        }\n\n        // Register with applet manager\n        // All threads are started, begin main process execution, now that we're in the clear\n        applet_manager.CreateAndInsertByFrontendAppletParameters(std::move(process), params);\n\n        if (Settings::values.gamecard_inserted) {\n            if (Settings::values.gamecard_current_game) {\n                fs_controller.SetGameCard(GetGameFileFromPath(virtual_filesystem, filepath));\n            } else if (!Settings::values.gamecard_path.GetValue().empty()) {\n                const auto& gamecard_path = Settings::values.gamecard_path.GetValue();\n                fs_controller.SetGameCard(GetGameFileFromPath(virtual_filesystem, gamecard_path));\n            }\n        }\n\n        perf_stats.emplace(params.program_id);\n        // Reset counters and set time origin to current frame\n        GetAndResetPerfStats();\n        perf_stats->BeginSystemFrame();\n\n        const FileSys::PatchManager pm(params.program_id, system.GetFileSystemController(), system.GetContentProvider());\n        auto const metadata = pm.GetControlMetadata();\n        std::string title_version = metadata.first != nullptr ? metadata.first->GetVersionString() : \"\";\n\n        GameSettings::LoadOverrides(params.program_id, gpu_core->Renderer());\n        if (auto room_member = Network::GetRoomMember().lock()) {\n            Network::GameInfo game_info;\n            game_info.name = name;\n            game_info.id = params.program_id;\n            game_info.version = title_version;\n            room_member->SendGameInfo(game_info);\n        }\n        return SystemResultStatus::Success;\n    }\n\n    void ShutdownMainProcess() {\n        SetShuttingDown(true);\n        Common::ADPF::Shutdown();\n\n        // Reset per-game flags\n        Settings::values.use_squashed_iterated_blend = false;\n\n        // Lichii #1952: the cheat VM runs on CoreTiming. Stop it before\n        // SyncPause(false), guest suspension, or service/process teardown.\n        // Its destructor unschedules the timer event and joins an active run.\n        cheat_engine.reset();\n\n        is_powered_on = false;\n        exit_locked = false;\n        exit_requested = false;\n        if (gpu_core)\n            gpu_core->NotifyShutdown();\n\n        if (audio_core) audio_core->Shutdown();\n        stop_event.request_stop();\n        core_timing.SyncPause(false);\n        Network::CancelPendingSocketOperations();\n        kernel.SuspendEmulation(true);\n        kernel.CloseServices();\n        kernel.ShutdownCores();\n        services.reset();\n        service_manager.reset();\n        fs_controller.Reset();\n        core_timing.ClearPendingEvents();\n        app_loader.reset();\n        audio_core.reset();\n        gpu_core.reset();\n"
        assert source.count(current) == 1, relative
        source = source.replace(current, previous, 1)
        assert blob(source) == "024e35e6e4274c0c8fc8fcb4450176c8c97bd984", relative
        return source
    if relative != "encore-active/eden/src/core/core.cpp":
        return source
    # Shared NCA ExeFS resolution is independent of historical teardown.
    for previous, current in (
        ("                                          return patch_manager.PatchExeFS(std::move(exefs), false);\n                                      });", "                                          return patch_manager.PatchExeFS(std::move(exefs), false);\n                                      }, content_provider.get());"),
        ("        const auto exefs = program->GetExeFS();", "        const auto exefs = content_provider\n            ? Loader::AppLoader_NCA::ResolveProgramExeFS(*program, *content_provider)\n            : program->GetExeFS();"),
        ("                                              patch_exefs = {}) {", "                                              patch_exefs = {},\n                                          const FileSys::ContentProvider* content_provider = nullptr) {"),
        ("#include \"core/loader/loader.h\"\n", "#include \"core/loader/loader.h\"\n#include \"core/loader/nca.h\"\n"),
    ):
        assert source.count(current) == 1, (relative, "NCA ExeFS resolver")
        source = source.replace(current, previous, 1)
    # Resolve effective NCA generation before kernel initialization, then retain
    # the exact historic teardown proof by reversing this independent delta.
    for previous, current in (
        ("                                      params.program_id, params.program_index);\n        if (is_ns2_program) {", "                                      params.program_id, params.program_index,\n                                      [&](u64 title_id, FileSys::VirtualDir exefs) {\n                                          if (!content_provider) return exefs;\n                                          const FileSys::PatchManager patch_manager(\n                                              title_id, fs_controller, *content_provider);\n                                          return patch_manager.PatchExeFS(std::move(exefs), false);\n                                      });\n        if (is_ns2_program) {"),
        ("        return check_npdm(exefs ? exefs->GetFile(\"main.npdm\") : nullptr);\n    };", "        return check_npdm(exefs ? exefs->GetFile(\"main.npdm\") : nullptr, exefs);\n    };"),
        ("        const bool switch2 = metadata.IsSwitch2();", "        bool switch2 = metadata.IsSwitch2();\n        // Only NCA-backed launches use PatchExeFS in their actual loader.\n        // Classify their effective metadata before selecting guest memory.\n        if (status == Loader::ResultStatus::Success && exefs && patch_exefs) {\n            const auto effective = patch_exefs(metadata.GetTitleID(), exefs);\n            const auto effective_npdm = effective ? effective->GetFile(\"main.npdm\") : nullptr;\n            if (effective_npdm && effective_npdm != npdm) {\n                status = metadata.Reload(effective_npdm);\n                switch2 = status == Loader::ResultStatus::Success\n                    ? metadata.IsSwitch2() : switch2 || metadata.IsSwitch2();\n            }\n        }"),
        ("        const auto status = metadata.Load(npdm);", "        auto status = metadata.Load(npdm);"),
        ("    const auto check_npdm = [](const FileSys::VirtualFile& npdm) {", "    const auto check_npdm = [&](const FileSys::VirtualFile& npdm,\n                                const FileSys::VirtualDir& exefs = {}) {"),
        ("                                          u64 program_id, std::size_t program_index) {\n    if (!file) {", "                                          u64 program_id, std::size_t program_index,\n                                          const std::function<FileSys::VirtualDir(u64, FileSys::VirtualDir)>&\n                                              patch_exefs = {}) {\n    if (!file) {"),
        ("#include <cstdio>\n", "#include <cstdio>\n#include <functional>\n"),
    ):
        assert source.count(current) == 1, (relative, "effective ExeFS generation")
        source = source.replace(current, previous, 1)
    # Container generation selection is independent of historical teardown.
    # Reverse only the verified pre-kernel delta, preserving the SHA oracle.
    for previous, current in (
        ("        case Loader::FileType::NCA:\n            return check_program_nca(std::make_shared<FileSys::NCA>(file));", "        case Loader::FileType::NCA:\n            return check_program_nca(std::make_shared<FileSys::NCA>(file));\n        case Loader::FileType::NAX: {\n            const FileSys::NAX nax{file};\n            if (nax.GetStatus() != Loader::ResultStatus::Success) return false;\n            return check_program_nca(nax.AsNCA());\n        }"),
        ("            return nsp.GetStatus() == Loader::ResultStatus::Success &&\n                   check_program_nca(nsp.GetNCA(\n                       nsp.GetProgramTitleID(), FileSys::ContentRecordType::Program));", "            if (nsp.GetStatus() != Loader::ResultStatus::Success) return false;\n            if (nsp.IsExtractedType()) {\n                const auto exefs = nsp.GetExeFS();\n                return check_npdm(exefs ? exefs->GetFile(\"main.npdm\") : nullptr);\n            }\n            return check_program_nca(nsp.GetNCA(\n                nsp.GetProgramTitleID(), FileSys::ContentRecordType::Program));"),
        ("        if (extracted) return check_npdm(extracted);", "        if (extracted && Loader::IdentifyFile(file) == Loader::FileType::DeconstructedRomDirectory)\n            return check_npdm(extracted);"),
        ("        const auto directory = file->GetContainingDirectory();", "        const auto directory = file->GetName() == \"main\"\n            ? file->GetContainingDirectory() : FileSys::VirtualDir{};"),
        ("const auto check_program_nca = [&](const std::shared_ptr<FileSys::NCA>& program)", "const auto check_program_nca = [&](const auto& program)"),
        ("#include \"core/file_sys/submission_package.h\"\n", "#include \"core/file_sys/submission_package.h\"\n#include \"core/file_sys/xts_archive.h\"\n"),
    ):
        assert source.count(current) == 1, (relative, "container generation probe")
        source = source.replace(current, previous, 1)
    # The NRO platform probe precedes kernel initialization, independently
    # of teardown. Reverse exactly this delta for the historical SHA audit.
    nro_probe = "        // NROs declare the platform in MOD0, not a neighbouring NPDM.\n        if (Loader::AppLoader_NRO::IdentifyType(file) == Loader::FileType::NRO) {\n            return Loader::AppLoader_NRO::IsSwitch2Nro(file);\n        }\n"
    nro_include = "#include \"core/loader/nro.h\"\n"
    assert source.count(nro_probe) == 1, (relative, "NRO generation probe")
    assert source.count(nro_include) == 1, (relative, "NRO declaration")
    source = source.replace(nro_probe, "", 1).replace(nro_include, "", 1)
    # Remove the current NS2 post-load process trace only from the
    # historical source reconstruction (not the compiled runtime).
    ns2_process_trace_block = r"""        // Standalone ExeFS registers NS2 SVC tracing in its loader; other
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

"""
    assert source.count(ns2_process_trace_block) == 1, ("NS2 process trace", relative)
    source = source.replace(ns2_process_trace_block, "", 1)
    # The NS2 diagnostic also added one include. Historical blob checks
    # must replay that exact additive delta along with its handler block.
    diagnostic_include = "#include <cstdio>\n"
    assert source.count(diagnostic_include) == 1, ("NS2 diagnostic include", relative)
    source = source.replace(diagnostic_include, "", 1)
    # New FC27 candidate releases SM-owned NVDRV handlers before KProcess
    # shutdown. Strip only this additive candidate from the historical
    # provenance reconstruction, not from the compiled source itself.
    post_join_handler_retire = "        // SM's factories can keep NVDRV devices alive after their server\n        // threads have joined. Drop those strong owners before KProcess\n        // retirement, but retain the SM object/ports until ShutdownCores.\n        if (service_manager) {\n            service_manager->ReleaseRegisteredHandlersForShutdown();\n            ::Eden::ReportStep(\"shutdown\", \"Completed service_manager.ReleaseRegisteredHandlersForShutdown()\");\n        }\n"
    assert source.count(post_join_handler_retire) == 1, ("SM/ NVDRV lifetime", relative)
    source = source.replace(post_join_handler_retire, "", 1)
    # Nov23 AM shutdown-race successor. Historical teardown provenance predates
    # DropPendingProcess(); remove only this exact call/report block on the audit copy.
    pending_process_release = "        // AM may never have taken the frontend-created application if the\n        // title was closed while services were still starting. Drop it now,\n        // after service loops stopped and before KProcess/kernel teardown.\n        applet_manager.DropPendingProcess();\n        ::Eden::ReportStep(\"shutdown\", \"Completed applet_manager.DropPendingProcess()\");\n"
    assert source.count(pending_process_release) == 1, ("AM pending-process lifetime", relative)
    source = source.replace(pending_process_release, "", 1)
    # PS5 FC27 23/11 host-service lifetime successor: wake SM waiters,
    # stop server loops and join retained host workers before ShutdownCores.
    # Undo only in this provenance copy before replaying older shutdown SHAs.
    host_lifetime_after = "        gpu_core.reset();\n        ::Eden::ReportStep(\"shutdown\", \"Completed gpu_core.reset()\");\n        if (service_manager) {\n            service_manager->Close();\n            ::Eden::ReportStep(\"shutdown\", \"Completed service_manager.Close()\");\n        }\n        kernel.CloseServices();\n        ::Eden::ReportStep(\"shutdown\", \"Completed kernel.CloseServices()\");\n        // Services owns the audio/VI host jthreads. Join them while their\n        // dummy KThreads still have a live kernel/scheduler to Close() into.\n        // Server managers have already stopped, so NVDRV owners can release\n        // their mappings without racing the destroyed GPU worker.\n        services.reset();\n        ::Eden::ReportStep(\"shutdown\", \"Completed services.reset()\");\n        kernel.ShutdownCores();"
    host_lifetime_before = "        gpu_core.reset();\n        ::Eden::ReportStep(\"shutdown\", \"Completed gpu_core.reset()\");\n        kernel.CloseServices();\n        ::Eden::ReportStep(\"shutdown\", \"Completed kernel.CloseServices()\");\n        // NVDRV's nvhost_as_gpu destructor can unpin NVMap pages and release\n        // its retained KProcess reference. Release those service owners while\n        // the process and scheduler are still alive; ShutdownCores terminates\n        // the guest processes and must come AFTER this cleanup. The GPU worker\n        // was joined above, so no GPU task can reuse the retired mappings.\n        services.reset();\n        ::Eden::ReportStep(\"shutdown\", \"Completed services.reset()\");\n        // A process finishing shutdown can still consult the SM owner.\n        // NVDRV services have already released their guest AS/page pins;\n        // retain the service manager itself until all kernel cores retire.\n        kernel.ShutdownCores();"
    assert source.count(host_lifetime_after) == 1, ("host-service lifetime", relative)
    source = source.replace(host_lifetime_after, host_lifetime_before, 1)

    # PS5 FC27 23/11: keep the SM owner alive until KProcess termination.
    # Reverse only on the provenance copy, never on the compiled C++ owner.
    after_service = (
        '        services.reset();\n'
        '        ::Eden::ReportStep("shutdown", "Completed services.reset()");\n'
        '        // A process finishing shutdown can still consult the SM owner.\n'
        '        // NVDRV services have already released their guest AS/page pins;\n'
        '        // retain the service manager itself until all kernel cores retire.\n'
        '        kernel.ShutdownCores();\n'
        '        ::Eden::ReportStep("shutdown", "Completed kernel.ShutdownCores()");\n'
        '        service_manager.reset();'
    )
    before_service = (
        '        services.reset();\n'
        '        ::Eden::ReportStep("shutdown", "Completed services.reset()");\n'
        '        service_manager.reset();\n'
        '        kernel.ShutdownCores();\n'
        '        ::Eden::ReportStep("shutdown", "Completed kernel.ShutdownCores()");'
    )
    assert source.count(after_service) == 1, ("FC27 SM lifetime", relative)
    source = source.replace(after_service, before_service, 1)

    # NUP pre-kernel selection is a verified post-#1932/#1952 runtime fix.
    # Undo its exact bytes on the audit copy, not the active C++ source.
    # The same source-selected NUP ExeFS view is needed before kernel init.
    raw_current = source.encode()
    current_digest = hashlib.sha1(
        b"blob " + str(len(raw_current)).encode() + b"\0" + raw_current).hexdigest()
    if current_digest == "df35fcd9db52452902f0cbd218c63dff2fd70cc0":
        nx_include = '#include "core/loader/nx.h"\n'
        nx_block = """        // NX carries the program platform in the verified catalog; select the
        // matching NS2 guest layout before allocating any process memory.
        if (Loader::AppLoader_NX::IdentifyType(file) == Loader::FileType::NX) {
            const auto nx_program = Loader::AppLoader_NX::ReadProgramPlatform(file, program_id);
            return nx_program && nx_program->platform == 2;
        }
"""
        assert source.count(nx_include) == source.count(nx_block) == 1
        source = source.replace(nx_include, "", 1).replace(nx_block, "", 1)
        raw_prev = source.encode()
        current_digest = hashlib.sha1(
            b"blob " + str(len(raw_prev)).encode() + b"\0" + raw_prev).hexdigest()
    assert current_digest == "a2721a630b8b32222ff586ea2db19ee726d4d5b9", current_digest
    new_exefs = """            const auto exefs = mount
                ? Eden::NupV1::Native::ContentSet(mount).ExeFS()
                : FileSys::VirtualDir{};"""
    old_exefs = """            const auto exefs = mount ? mount->Effective(Eden::NupV1::ContentView::ExeFS)
                                     : FileSys::VirtualDir{};"""
    assert source.count(new_exefs) == 1
    source = source.replace(new_exefs, old_exefs, 1)
    assert source.count('#include "nup_v1_native_content.h"\n') == 1
    source = source.replace('#include "nup_v1_native_content.h"\n', "", 1)
    raw = source.encode()
    current_sha = hashlib.sha1(b"blob " + str(len(raw)).encode() + b"\0" + raw).hexdigest()
    assert current_sha == "f37b975a0e251aa3f027b261f61d02fbf8506912", current_sha
    assert source.count('#include "nup_v1_native_vfs.h"\n') == 1
    source = source.replace('#include "nup_v1_native_vfs.h"\n', "", 1)
    nup_block = "        // NUP is a first-class NS1/NS2 container, but IdentifyFile() in the\n        // pinned vendor loader does not know it. The NUP bridge is selected\n        // by the native CMake graph and validates the same effective ExeFS.\n        // Probe its bounded main.npdm BEFORE allocating guest kernel memory,\n        // rather than silently using the smaller NS1 layout for an NS2 title.\n        if (Eden::NupV1::Native::HasNupV1Header(file)) {\n            const auto mount = Eden::NupV1::Native::Mount::Open(file);\n            const auto exefs = mount ? mount->Effective(Eden::NupV1::ContentView::ExeFS)\n                                     : FileSys::VirtualDir{};\n            const auto npdm = exefs ? exefs->GetFile(\"main.npdm\") : nullptr;\n            constexpr std::size_t MaxNupNpdmBytes = 4U * 1024U * 1024U;\n            return npdm && npdm->GetSize() > 0 &&\n                   npdm->GetSize() <= MaxNupNpdmBytes && check_npdm(npdm);\n        }\n"
    assert source.count(nup_block) == 1
    source = source.replace(nup_block, "", 1)
    old_raw = source.encode()
    old_sha = hashlib.sha1(b"blob " + str(len(old_raw)).encode() + b"\0" + old_raw).hexdigest()
    assert old_sha == "0110907a727b5d0ed15286298f851b59b30f1eb6", old_sha
    # The release PS5 Core::System must retire NVDRV-owned AS/pins and
    # KProcess references before ShutdownCores ends the guest process.
    # Reconstruct the qualified predecessor only for historical SHA checks.
    nvdrv_current = "        kernel.CloseServices();\n        ::Eden::ReportStep(\"shutdown\", \"Completed kernel.CloseServices()\");\n        // NVDRV's nvhost_as_gpu destructor can unpin NVMap pages and release\n        // its retained KProcess reference. Release those service owners while\n        // the process and scheduler are still alive; ShutdownCores terminates\n        // the guest processes and must come AFTER this cleanup. The GPU worker\n        // was joined above, so no GPU task can reuse the retired mappings.\n        services.reset();\n        ::Eden::ReportStep(\"shutdown\", \"Completed services.reset()\");\n        service_manager.reset();\n        kernel.ShutdownCores();\n        ::Eden::ReportStep(\"shutdown\", \"Completed kernel.ShutdownCores()\");"
    nvdrv_predecessor = "        kernel.CloseServices();\n        ::Eden::ReportStep(\"shutdown\", \"Completed kernel.CloseServices()\");\n        kernel.ShutdownCores();\n        ::Eden::ReportStep(\"shutdown\", \"Completed kernel.ShutdownCores()\");\n        services.reset();\n        ::Eden::ReportStep(\"shutdown\", \"Completed services.reset()\");\n        service_manager.reset();"
    assert source.count(nvdrv_current) == 1, (relative, "NVDRV before KProcess shutdown")
    shutdown = source.split("    void ShutdownMainProcess() {", 1)[1].split(
        "\n    bool IsShuttingDown()", 1)[0]
    assert shutdown.index("gpu_core.reset();") < shutdown.index("kernel.CloseServices();") < (
        shutdown.index("services.reset();")) < shutdown.index("service_manager.reset();") < (
        shutdown.index("kernel.ShutdownCores();"))
    source = source.replace(nvdrv_current, nvdrv_predecessor, 1)
    early = '''        ::Eden::ReportStep("shutdown", "Completed kernel.SuspendEmulation(true)");
        // GPU::Impl owns the Vulkan worker, scheduler, channel states and
        // renderer; native NVDRV address spaces own the GMMU/NvMap backing
        // those channel states reference. Once guest CPU cores are suspended,
        // join and destroy the GPU BEFORE CloseServices can release the
        // channel's address space. The old order could let the GPU worker or
        // renderer touch already-unpinned guest memory during exit/relaunch.
        // Keep Host1x and the NVDRV containers alive throughout GPU teardown.
        gpu_core.reset();
        ::Eden::ReportStep("shutdown", "Completed gpu_core.reset()");
        kernel.CloseServices();'''
    legacy = '''        ::Eden::ReportStep("shutdown", "Completed kernel.SuspendEmulation(true)");
        kernel.CloseServices();'''
    late = '''        app_loader.reset();
        audio_core.reset();
        host1x_core.reset();'''
    old_late = '''        app_loader.reset();
        audio_core.reset();
        gpu_core.reset();
        ::Eden::ReportStep("shutdown", "Completed gpu_core.reset()");
        host1x_core.reset();'''
    assert source.count(early) == 1 and source.count(late) == 1, relative
    shutdown = source.split("    void ShutdownMainProcess() {", 1)[1].split(
        "\n    bool IsShuttingDown()", 1)[0]
    assert shutdown.index("kernel.SuspendEmulation(true);") < shutdown.index(
        "gpu_core.reset();") < shutdown.index("kernel.CloseServices();")
    assert shutdown.index("gpu_core.reset();") < shutdown.index("services.reset();")
    return source.replace(early, legacy, 1).replace(late, old_late, 1)
cores = {
    "encore-active/eden/src/core/core_standard.cpp":
        "5fbd4b90de30d20bff7a9fe07be85e4fc187fa93",
    "encore-active/eden/src/core/core_native.cpp":
        "ba5b2cf06c5885bafc2e16c424bc146e24455b00",
    "encore-active/eden/src/core/core.cpp":
        "7e3159eb648e92cca3543cfd01bcfd26a0caa135",
}

loader_after = """            // The kernel was initialized before loader admission. Leaving it
            // alive retains lists into device memory already being destroyed,
            // and can crash during failed-launch teardown or next title.
            // Lichii #1932: the local KProcess must die while its kernel is alive.
            process.reset();
            ShutdownMainProcess();"""
loader_before = """            // The kernel was initialized before loader admission. Leaving it
            // alive retains lists into device memory already being destroyed,
            // and can crash during failed-launch teardown or next title.
            ShutdownMainProcess();"""
shutdown_after = """        debugger.reset();
        {
            // Lichii #1932: these are kernel-owned objects. Destroy them while
            // the kernel still exists; keep queued general-channel bytes for
            // the next kernel/session.
            std::scoped_lock lk{general_channel_mutex};
            general_channel_event.reset();
            general_channel_context.reset();
        }
        kernel.Shutdown();"""
shutdown_before = """        debugger.reset();
        kernel.Shutdown();"""
ensure_after = """            general_channel_context.emplace(system, "GeneralChannel");
            general_channel_event.emplace(*general_channel_context);
            if (!general_channel.empty()) {
                general_channel_event->Signal(kernel);
            }
        }"""
ensure_before = """            general_channel_context.emplace(system, "GeneralChannel");
            general_channel_event.emplace(*general_channel_context);
        }"""
pop_after = """bool System::TryPopGeneralChannel(std::vector<u8>& out_data) {
    std::scoped_lock lk{impl->general_channel_mutex};
    if (impl->general_channel.empty()) {
        return false;
    }
    // A queue can survive a kernel restart while its old Event cannot.
    impl->EnsureGeneralChannelInitialized(*this);
    out_data = std::move(impl->general_channel.back());"""
pop_before = """bool System::TryPopGeneralChannel(std::vector<u8>& out_data) {
    std::scoped_lock lk{impl->general_channel_mutex};
    if (!impl->general_channel_event || impl->general_channel.empty()) {
        return false;
    }
    out_data = std::move(impl->general_channel.back());"""

def blob(text: str) -> str:
    raw = text.encode()
    return hashlib.sha1(b"blob " + str(len(raw)).encode() + b"\0" + raw).hexdigest()

for relative, predecessor in cores.items():
    source = remove_native_gpu_teardown_fix((ROOT / relative).read_text(), relative)
    load = source.split("    SystemResultStatus Load(", 1)[1].split(
        "\n    void ShutdownMainProcess()", 1)[0]
    assert load.count("process.reset();") == 3, (relative, "three failed-load owners")
    assert load.count(loader_after) == 1, (relative, "loader reset")

    shutdown = source.split("    void ShutdownMainProcess() {", 1)[1].split(
        "\n    bool IsShuttingDown()", 1)[0]
    assert shutdown.count(shutdown_after) == 1, (relative, "kernel-owned event teardown")
    assert "general_channel.clear()" not in shutdown, relative
    assert shutdown.index("general_channel_event.reset();") < shutdown.index(
        "general_channel_context.reset();") < shutdown.index("kernel.Shutdown();")

    ensure = source.split("    void EnsureGeneralChannelInitialized(System& system) {", 1)[1].split(
        "\n    }\n};", 1)[0] + "\n    }"
    assert ensure.count(ensure_after.strip()) == 1, (relative, "recreate signal")
    assert ensure.index("general_channel_event.emplace") < ensure.index(
        "general_channel_event->Signal(kernel)")

    assert source.count(pop_after) == 1, (relative, "TryPop queue-first")
    pop = source.split("bool System::TryPopGeneralChannel", 1)[1].split(
        "\n}\n\nService::Event&", 1)[0]
    assert pop.index("general_channel.empty()") < pop.index(
        "EnsureGeneralChannelInitialized(*this)") < pop.index("general_channel.back()")

    predecessor_text = source
    for after, before, label in (
        (loader_after, loader_before, "failed-loader"),
        (shutdown_after, shutdown_before, "teardown"),
        (ensure_after, ensure_before, "recreate"),
        (pop_after, pop_before, "pop"),
    ):
        assert predecessor_text.count(after) == 1, (relative, label)
        predecessor_text = predecessor_text.replace(after, before, 1)
    assert blob(predecessor_text) == predecessor, (
        relative, blob(predecessor_text), predecessor)

print("SHUTDOWN_GENERAL_CHANNEL_1932_SOURCE_PASS core_variants=3 failed_load_resets=3"
      " event_before_kernel=1 queue_survives=1 restart_signal=1 predecessors_exact=3")
