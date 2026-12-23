// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/alignment.h"
#include "common/common_funcs.h"
#include "common/common_types.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/settings.h"
#ifdef EDEN_NS2_GUEST_COUNTER
#include "common/cpu_features.h"
#include "common/scope_exit.h"
#include "encore/guest_counter_policy.h"
#endif
#include "common/random.h"
#include "common/swap.h"
#include "core/core.h"
#include "core/file_sys/control_metadata.h"
#include "core/file_sys/program_metadata.h"
#include "core/file_sys/romfs_factory.h"
#include "core/file_sys/vfs/vfs_offset.h"
#include "core/hle/kernel/code_set.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/k_thread.h"
#include "core/hle/service/filesystem/filesystem.h"
#include <limits>
#include "core/loader/nro.h"
#include "core/memory.h"

#ifdef HAS_NCE
#include "core/arm/nce/patcher.h"
#endif

namespace Loader {

struct NroSegmentHeader {
    u32_le offset;
    u32_le size;
};
static_assert(sizeof(NroSegmentHeader) == 0x8, "NroSegmentHeader has incorrect size.");

struct NroHeader {
    INSERT_PADDING_BYTES(0x4);
    u32_le module_header_offset;
    u32 magic_ext1;
    u32 magic_ext2;
    u32_le magic;
    INSERT_PADDING_BYTES(0x4);
    u32_le file_size;
    INSERT_PADDING_BYTES(0x4);
    std::array<NroSegmentHeader, 3> segments; // Text, RoData, Data (in that order)
    u32_le bss_size;
    INSERT_PADDING_BYTES(0x44);
};
static_assert(sizeof(NroHeader) == 0x80, "NroHeader has incorrect size.");

struct ModHeader {
    u32_le magic;
    u32_le dynamic_offset;
    u32_le bss_start_offset;
    u32_le bss_end_offset;
    u32_le unwind_start_offset;
    u32_le unwind_end_offset;
    u32_le module_offset; // Offset to runtime-generated module object. typically equal to .bss base
};
static_assert(sizeof(ModHeader) == 0x1c, "ModHeader has incorrect size.");

struct AssetSection {
    u64_le offset;
    u64_le size;
};
static_assert(sizeof(AssetSection) == 0x10, "AssetSection has incorrect size.");

struct AssetHeader {
    u32_le magic;
    u32_le format_version;
    AssetSection icon;
    AssetSection nacp;
    AssetSection romfs;
};
static_assert(sizeof(AssetHeader) == 0x38, "AssetHeader has incorrect size.");

AppLoader_NRO::AppLoader_NRO(FileSys::VirtualFile file_) : AppLoader(std::move(file_)) {
    NroHeader nro_header{};
    if (file->ReadObject(&nro_header) != sizeof(NroHeader)) {
        return;
    }

    if (file->GetSize() >= nro_header.file_size + sizeof(AssetHeader)) {
        const u64 offset = nro_header.file_size;
        AssetHeader asset_header{};
        if (file->ReadObject(&asset_header, offset) != sizeof(AssetHeader)) {
            return;
        }

        if (asset_header.format_version != 0) {
            LOG_WARNING(Loader,
                        "NRO Asset Header has format {}, currently supported format is 0. If "
                        "strange glitches occur with metadata, check NRO assets.",
                        asset_header.format_version);
        }

        if (asset_header.magic != Common::MakeMagic('A', 'S', 'E', 'T')) {
            return;
        }

        if (asset_header.nacp.size > 0) {
            nacp = std::make_unique<FileSys::NACP>(std::make_shared<FileSys::OffsetVfsFile>(
                file, asset_header.nacp.size, offset + asset_header.nacp.offset, "Control.nacp"));
        }

        if (asset_header.romfs.size > 0) {
            romfs = std::make_shared<FileSys::OffsetVfsFile>(
                file, asset_header.romfs.size, offset + asset_header.romfs.offset, "game.romfs");
        }

        if (asset_header.icon.size > 0) {
            icon_data = file->ReadBytes(asset_header.icon.size, offset + asset_header.icon.offset);
        }
    }
}

AppLoader_NRO::~AppLoader_NRO() = default;

FileType AppLoader_NRO::IdentifyType(const FileSys::VirtualFile& nro_file) {
    // Read NSO header
    NroHeader nro_header{};
    if (sizeof(NroHeader) != nro_file->ReadObject(&nro_header)) {
        return FileType::Error;
    }
    if (nro_header.magic == Common::MakeMagic('N', 'R', 'O', '0')) {
        return FileType::NRO;
    }
    return FileType::Error;
}

bool AppLoader_NRO::IsHomebrew() {
    // Read NSO header
    NroHeader nro_header{};
    if (sizeof(NroHeader) != file->ReadObject(&nro_header)) {
        return false;
    }
    return nro_header.magic_ext1 == Common::MakeMagic('H', 'O', 'M', 'E') &&
           nro_header.magic_ext2 == Common::MakeMagic('B', 'R', 'E', 'W');
}

// libounce NroOunceInfo v1 (9382b1ec, 2026-11-13), in MOD0's known
// extension records. This is a declared target, not a signature or entitlement.
static bool NroTargetsSwitch2(std::span<const u8> bytes, size_t file_size) {
    if (bytes.size() < 0x80) {
        return false;
    }
    const auto word = [&](size_t offset) -> u32 {
        return u32{bytes[offset]} | (u32{bytes[offset + 1]} << 8) |
               (u32{bytes[offset + 2]} << 16) | (u32{bytes[offset + 3]} << 24);
    };
    const size_t declared_size = word(0x18);
    const size_t text_size = word(0x24);
    if (word(0x10) != Common::MakeMagic('N', 'R', 'O', '0') ||
        declared_size < 0x80 || declared_size > file_size || word(0x20) != 0 ||
        text_size < 0x80 || text_size > declared_size) {
        return false;
    }
    const size_t limit = (std::min)({bytes.size(), text_size, size_t{0x1000}});
    const size_t mod0 = word(4);
    constexpr size_t mod0_size = 0x1c;
    constexpr size_t extension_size = 0xc;
    if (mod0 < 0x80 || mod0 > limit || limit - mod0 < mod0_size ||
        word(mod0) != Common::MakeMagic('M', 'O', 'D', '0')) {
        return false;
    }
    size_t offset = mod0 + mod0_size;
    for (unsigned index = 0; index < 8 && limit - offset >= extension_size;
         ++index, offset += extension_size) {
        const u32 magic = word(offset);
        if (magic == Common::MakeMagic('O', 'U', 'N', '0')) {
            return word(offset + 4) == 2 && word(offset + 8) == 1;
        }
        if (magic != Common::MakeMagic('L', 'N', 'Y', '0') &&
            magic != Common::MakeMagic('L', 'N', 'Y', '1') &&
            magic != Common::MakeMagic('L', 'N', 'Y', '2')) {
            return false;
        }
    }
    return false;
}

bool AppLoader_NRO::IsSwitch2Nro(const FileSys::VirtualFile& file) {
    if (!file) {
        return false;
    }
    const size_t file_size = file->GetSize();
    const auto prefix = file->ReadBytes((std::min)(file_size, size_t{0x1000}), 0);
    return NroTargetsSwitch2(prefix, file_size);
}

static constexpr u32 PageAlignSize(u32 size) {
    return static_cast<u32>((size + Core::Memory::YUZU_PAGEMASK) & ~Core::Memory::YUZU_PAGEMASK);
}

// Only translate a real SDMC-resident executable into the guest namespace.
static std::string NroArgvZero(const FileSys::VfsFile& file) {
    std::error_code ec;
    const auto relative = std::filesystem::relative(
        std::filesystem::path{file.GetFullPath()},
        Common::FS::GetEdenPath(Common::FS::EdenPath::SDMCDir), ec);
    if (ec || relative.empty() || relative.is_absolute() ||
        relative == "." || *relative.begin() == "..") {
        return "homebrew";
    }
    const auto name = relative.generic_string();
    // The homebrew ABI uses double-quoted arguments, not shell escaping.
    if (name.find_first_of("\"\r\n") != std::string::npos) {
        return "homebrew";
    }
    return "\"sdmc:/" + name + "\"";
}

static bool LoadNroImpl(Core::System& system, Kernel::KProcess& process,
                        const std::vector<u8>& data, const FileSys::VfsFile& file) {
    if (data.size() < sizeof(NroHeader)) {
        return {};
    }

    // Read NSO header
    NroHeader nro_header{};
    std::memcpy(&nro_header, data.data(), sizeof(NroHeader));
    if (nro_header.magic != Common::MakeMagic('N', 'R', 'O', '0')) {
        return {};
    }

    // Only copy bytes belonging to the NRO code image. The appended ASET
    // asset blob is not part of that image; more importantly, an unpadded
    // NRO can end exactly at file_size. Copying PageAlignSize(file_size)
    // from the input reads past its allocation in that valid case.
    constexpr u32 MaxAlignable = std::numeric_limits<u32>::max() -
                                 Core::Memory::YUZU_PAGEMASK;
    const auto code_bytes = static_cast<std::size_t>(nro_header.file_size);
    if (code_bytes < sizeof(NroHeader) || code_bytes > data.size() ||
        nro_header.file_size > MaxAlignable || nro_header.bss_size > MaxAlignable) {
        LOG_ERROR(Loader, "Invalid NRO image/BSS length");
        return false;
    }
    const auto aligned_image_size = PageAlignSize(nro_header.file_size);
    if (nro_header.module_header_offset > code_bytes ||
        code_bytes - nro_header.module_header_offset < sizeof(ModHeader)) {
        LOG_ERROR(Loader, "NRO MOD0 header outside declared code image");
        return false;
    }

    // Value-initialization zero-pads the final page; never copy trailing
    // ASET bytes into executable guest memory.
    std::vector<u8> program_image(aligned_image_size);
    std::memcpy(program_image.data(), data.data(), code_bytes);

    Kernel::CodeSet codeset;
    for (std::size_t i = 0; i < nro_header.segments.size(); ++i) {
        const auto& segment = nro_header.segments[i];
        if (segment.offset > code_bytes ||
            segment.size > code_bytes - segment.offset ||
            segment.size > MaxAlignable) {
            LOG_ERROR(Loader, "NRO segment {} outside declared code image", i);
            return false;
        }
        codeset.segments[i].addr = segment.offset;
        codeset.segments[i].offset = segment.offset;
        codeset.segments[i].size = PageAlignSize(segment.size);
    }

    // Default .bss to NRO header BSS size when MOD0 is unavailable.
    u32 bss_size{PageAlignSize(nro_header.bss_size)};
    ModHeader mod_header{};
    std::memcpy(&mod_header, program_image.data() + nro_header.module_header_offset,
                sizeof(ModHeader));

    const bool has_mod_header{mod_header.magic == Common::MakeMagic('M', 'O', 'D', '0')};
    if (has_mod_header) {
        if (mod_header.bss_end_offset < mod_header.bss_start_offset ||
            mod_header.bss_end_offset - mod_header.bss_start_offset > MaxAlignable) {
            LOG_ERROR(Loader, "Invalid NRO MOD0 BSS range");
            return false;
        }
        bss_size = PageAlignSize(mod_header.bss_end_offset - mod_header.bss_start_offset);
    }

    if (static_cast<u64>(codeset.DataSegment().size) + bss_size >
            std::numeric_limits<u32>::max() ||
        static_cast<u64>(program_image.size()) + bss_size >
            std::numeric_limits<u32>::max()) {
        LOG_ERROR(Loader, "NRO image/BSS size exceeds 32-bit guest layout");
        return false;
    }
    codeset.DataSegment().size += bss_size;
    program_image.resize(program_image.size() + bss_size);
    struct ConfigEntry {
        u32_le key;
        u32_le flags;
        u64_le value[2];
    };
    static_assert(sizeof(ConfigEntry) == 0x18);
    // AArch64 encoding for svc #0x7 (ExitProcess).
    constexpr u32 kSvcExitProcessInstruction = 0xD40000E1;
    constexpr size_t kNumEntries = 4; // MainThreadHandle, AppletType, Argv, EndOfList
    constexpr size_t kConfigTableSize = kNumEntries * sizeof(ConfigEntry);
    // Every NRO is entered through the homebrew ABI, even without explicit
    // command-line options. libnx/libounce distinguish that from an NSO by
    // x0=ConfigEntry* and x1=-1. Omitting the table made NROs appear to be
    // NSOs and suppressed their argv[0], including NXEngine's SDMC userdata
    // path. This is a loader-wide ABI fix, not a title-specific workaround.
    std::string argv_string = NroArgvZero(file);
    size_t args_offset_in_image = 0;
    std::optional<size_t> exit_process_offset_in_image;
    const auto& program_args = Settings::values.program_args.GetValue();
    // The guest libnx argv parser reserves 0x9000 bytes. Check before
    // concatenation to avoid silently truncating the guest argument table.
    constexpr size_t kMaxNroArgvBytes = 0x9000;
    if (argv_string.size() > kMaxNroArgvBytes - 2 ||
        program_args.size() > kMaxNroArgvBytes - argv_string.size() - 2) {
        LOG_ERROR(Loader, "NRO homebrew argv exceeds libnx's bounded argument buffer");
        return false;
    }
    if (!program_args.empty()) {
        argv_string.push_back(' ');
        argv_string += program_args;
    }
    argv_string.push_back('\0');

    {
        const auto& code = codeset.CodeSegment();
        const size_t code_end = (std::min)(program_image.size(), code.offset + code.size);
        for (size_t offset = code.offset; offset + sizeof(u32) <= code_end; offset += sizeof(u32)) {
            u32 instruction{};
            std::memcpy(&instruction, program_image.data() + offset, sizeof(instruction));
            if (instruction == kSvcExitProcessInstruction) {
                exit_process_offset_in_image = offset;
                break;
            }
        }
        if (!exit_process_offset_in_image) {
            LOG_WARNING(Loader,
                        "Unable to find svcExitProcess in NRO; returning from main may fault");
        }

        const size_t entries_and_argv =
            Common::AlignUp(kConfigTableSize + argv_string.size(), Core::Memory::YUZU_PAGESIZE);
        if (entries_and_argv > std::numeric_limits<u32>::max() - codeset.DataSegment().size ||
            program_image.size() > std::numeric_limits<u32>::max() - entries_and_argv) {
            LOG_ERROR(Loader, "NRO homebrew environment exceeds the 32-bit image layout");
            return false;
        }
        args_offset_in_image = program_image.size();
        codeset.DataSegment().size += static_cast<u32>(entries_and_argv);
        program_image.resize(args_offset_in_image + entries_and_argv);
    }
    size_t image_size = program_image.size();

#ifdef HAS_NCE
    const auto& code = codeset.CodeSegment();

    // NROs always have a 39-bit address space.
    Settings::SetNceEnabled(true);

    // Create NCE patcher
    Core::NCE::Patcher patch{};

    if (Settings::IsNceEnabled()) {
        // Patch SVCs and MRS calls in the guest code
        patch.PatchText(program_image, code);

        // We only support PostData patching for NROs.
        ASSERT(patch.GetPatchMode() == Core::NCE::PatchMode::PostData);

        // Update patch section.
        auto& patch_segment = codeset.PatchSegment();
        patch_segment.addr = image_size;
        patch_segment.size = static_cast<u32>(patch.GetSectionSize());

        // Add patch section size to the module size.
        image_size += patch_segment.size;
    }
#endif

    // Enable direct memory mapping in case of NCE.
    const u64 fastmem_base = [&]() -> size_t {
        if (Settings::IsNceEnabled()) {
            auto& buffer = system.DeviceMemory().buffer;
            buffer.EnableDirectMappedAddress();
            return reinterpret_cast<u64>(buffer.VirtualBasePointer());
        }
        return 0;
    }();

    // TODO: this is bad form of ASLR, it sucks
    std::uintptr_t aslr_offset = ((::Settings::values.rng_seed_enabled.GetValue()
        ? ::Settings::values.rng_seed.GetValue() : Common::Random::Random64(0)) << 12) & 0xfff000;

    // Setup the process code layout using the validated NRO generation.
    const auto metadata = FileSys::ProgramMetadata::GetDefaultForHomebrew(
        NroTargetsSwitch2(data, data.size()));
#ifdef EDEN_NS2_GUEST_COUNTER
    const bool previous_switch2 = Eden::GuestCounter::Rate() == Eden::GuestCounter::Switch2Hz;
    bool clock_committed = false;
    SCOPE_EXIT {
        if (!clock_committed)
            Eden::GuestCounter::SelectProgram(previous_switch2, Common::g_cpu_caps.tsc_frequency);
    };
    // LoadFromMetadata constructs the JIT interfaces. Set CNTFRQ before
    // that handoff, rather than after a guest core has baked in its rate.
    Eden::GuestCounter::SelectProgram(metadata.IsSwitch2(), Common::g_cpu_caps.tsc_frequency);
#endif
    if (process
            .LoadFromMetadata(system.Kernel(), metadata, image_size, fastmem_base, aslr_offset)
            .IsError()) {
        return false;
    }

    // Relocate code patch and copy to the program_image if running under NCE.
    // This needs to be after LoadFromMetadata so we can use the process entry point.
#ifdef HAS_NCE
    if (Settings::IsNceEnabled()) {
        patch.RelocateAndCopy(process.GetEntryPoint(), code, program_image,
                              &process.GetPostHandlers());
    }
#endif

    // Load codeset for current process
    codeset.memory = std::move(program_image);
    process.LoadModule(system.Kernel(), std::move(codeset), process.GetEntryPoint());
    if (!argv_string.empty()) {
        constexpr u32 kEntryEndOfList = 0;
        constexpr u32 kEntryMainThreadHandle = 1;
        constexpr u32 kEntryArgv = 5;
        constexpr u32 kEntryAppletType = 7;
        constexpr u32 kAppletTypeApplication = 0;

        const u64 base = GetInteger(process.GetEntryPoint());
        const u64 config_addr = base + args_offset_in_image;
        const u64 argv_addr = config_addr + kConfigTableSize;

        const ConfigEntry entries[kNumEntries] = {
            {kEntryMainThreadHandle, 0, {0, 0}}, // Value[0] patched in Run()
            {kEntryAppletType,       0, {kAppletTypeApplication, 0}},
            {kEntryArgv,             0, {0, argv_addr}},
            {kEntryEndOfList,        0, {0, 0}},
        };
        process.GetMemory().WriteBlock(Common::ProcessAddress{config_addr}, entries, sizeof(entries));
        process.GetMemory().WriteBlock(Common::ProcessAddress{argv_addr}, argv_string.data(), argv_string.size());
        constexpr size_t kMainThreadHandleValueOffset = offsetof(ConfigEntry, value);
        process.SetArgPointer(Kernel::KProcessAddress{config_addr});
        if (exit_process_offset_in_image) {
            process.SetArgReturnAddress(Kernel::KProcessAddress{base + *exit_process_offset_in_image});
        }
        process.SetMainThreadHandleAddr(Kernel::KProcessAddress{config_addr + kMainThreadHandleValueOffset});
    }

#ifdef EDEN_NS2_GUEST_COUNTER
    clock_committed = true;
#endif
    return true;
}

bool AppLoader_NRO::LoadNro(Core::System& system, Kernel::KProcess& process,
                            const FileSys::VfsFile& nro_file) {
    return LoadNroImpl(system, process, nro_file.ReadAllBytes(), nro_file);
}

AppLoader_NRO::LoadResult AppLoader_NRO::Load(Kernel::KProcess& process, Core::System& system) {
    if (is_loaded) {
        return {ResultStatus::ErrorAlreadyLoaded, {}};
    }

    if (!LoadNro(system, process, *file)) {
        return {ResultStatus::ErrorLoadingNRO, {}};
    }

    u64 program_id{};
    ReadProgramId(program_id);
    system.GetFileSystemController().RegisterProcess(
        process.GetProcessId(), program_id,
        std::make_unique<FileSys::RomFSFactory>(*this, system.GetContentProvider(),
                                                system.GetFileSystemController()));

    is_loaded = true;
    return {ResultStatus::Success, LoadParameters{Kernel::KThread::DefaultThreadPriority,
                                                  Core::Memory::DEFAULT_STACK_SIZE}};
}

ResultStatus AppLoader_NRO::ReadIcon(std::vector<u8>& buffer) {
    if (icon_data.empty()) {
        return ResultStatus::ErrorNoIcon;
    }

    buffer = icon_data;
    return ResultStatus::Success;
}

ResultStatus AppLoader_NRO::ReadProgramId(u64& out_program_id) {
    if (nacp == nullptr) {
        return ResultStatus::ErrorNoControl;
    }

    out_program_id = nacp->GetTitleId();
    return ResultStatus::Success;
}

ResultStatus AppLoader_NRO::ReadRomFS(FileSys::VirtualFile& dir) {
    if (romfs == nullptr) {
        return ResultStatus::ErrorNoRomFS;
    }

    dir = romfs;
    return ResultStatus::Success;
}

ResultStatus AppLoader_NRO::ReadTitle(std::string& title) {
    if (nacp == nullptr) {
        return ResultStatus::ErrorNoControl;
    }

    title = nacp->GetApplicationName();
    return ResultStatus::Success;
}

ResultStatus AppLoader_NRO::ReadControlData(FileSys::NACP& control) {
    if (nacp == nullptr) {
        return ResultStatus::ErrorNoControl;
    }

    control = *nacp;
    return ResultStatus::Success;
}

bool AppLoader_NRO::IsRomFSUpdatable() const {
    return false;
}

} // namespace Loader
