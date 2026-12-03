// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include "common/settings.h"
#include "common/random.h"
#include "core/file_sys/kernel_executable.h"
#include "core/file_sys/program_metadata.h"
#include "core/hle/kernel/code_set.h"
#include "core/hle/kernel/k_page_table.h"
#include "core/hle/kernel/k_process.h"
#include "core/loader/kip.h"
#include "core/memory.h"

namespace Loader {

namespace {
constexpr u64 PageAlignSize(u64 size) {
    return (size + Core::Memory::YUZU_PAGEMASK) & ~u64(Core::Memory::YUZU_PAGEMASK);
}

bool BuildKipCodeSet(const FileSys::KIP& kip, Kernel::CodeSet& codeset) {
    const std::array sections{kip.GetTextSection(), kip.GetRODataSection(), kip.GetDataSection()};
    const std::array offsets{kip.GetTextOffset(), kip.GetRODataOffset(), kip.GetDataOffset()};
    constexpr u64 MaxSize = std::numeric_limits<u32>::max();
    if (sections[0].empty() || offsets[0] != 0) {
        return false;
    }

    u64 image_end = 0;
    for (std::size_t i = 0; i < sections.size(); ++i) {
        const u64 offset = offsets[i];
        const u64 bytes = sections[i].size();
        if (bytes > MaxSize) {
            return false;
        }
        u64 end = PageAlignSize(offset + bytes);
        if (i == 2 && kip.GetBSSSize() != 0) {
            const u64 bss_offset = kip.GetBSSOffset();
            if (bss_offset < offset + bytes) {
                return false;
            }
            end = PageAlignSize(bss_offset + u64(kip.GetBSSSize()));
        } else if (bytes == 0) {
            continue;
        }
        if ((offset & Core::Memory::YUZU_PAGEMASK) != 0 || offset < image_end ||
            end > MaxSize) {
            return false;
        }
        auto& segment = codeset.segments[i];
        segment.addr = offset;
        segment.offset = offset;
        segment.size = static_cast<u32>(end - offset);
        image_end = end;
    }

    codeset.memory.resize(static_cast<std::size_t>(image_end));
    for (std::size_t i = 0; i < sections.size(); ++i) {
        if (!sections[i].empty()) {
            std::memcpy(codeset.memory.data() + offsets[i], sections[i].data(), sections[i].size());
        }
    }
    return true;
}
} // Anonymous namespace

AppLoader_KIP::AppLoader_KIP(FileSys::VirtualFile file_)
    : AppLoader(std::move(file_)), kip(std::make_unique<FileSys::KIP>(file)) {}

AppLoader_KIP::~AppLoader_KIP() = default;

FileType AppLoader_KIP::IdentifyType(const FileSys::VirtualFile& in_file) {
    u32_le magic{};
    if (in_file->GetSize() < sizeof(u32) || in_file->ReadObject(&magic) != sizeof(u32)) {
        return FileType::Error;
    }

    if (magic == Common::MakeMagic('K', 'I', 'P', '1')) {
        return FileType::KIP;
    }

    return FileType::Error;
}

FileType AppLoader_KIP::GetFileType() const {
    return (kip != nullptr && kip->GetStatus() == ResultStatus::Success) ? FileType::KIP
                                                                         : FileType::Error;
}

AppLoader::LoadResult AppLoader_KIP::Load(Kernel::KProcess& process,
                                          [[maybe_unused]] Core::System& system) {
    if (is_loaded) {
        return {ResultStatus::ErrorAlreadyLoaded, {}};
    }

    if (kip == nullptr) {
        return {ResultStatus::ErrorNullFile, {}};
    }

    if (kip->GetStatus() != ResultStatus::Success) {
        return {kip->GetStatus(), {}};
    }

    // Execution width and address-space width are independent KIP flags.
    const auto address_space = kip->Is39BitAddressSpace()
        ? FileSys::ProgramAddressSpaceType::Is39Bit
        : FileSys::ProgramAddressSpaceType::Is32Bit;

    // Keep the existing application-path resource and capability policy until
    // initial-process loading is qualified. Only correct the CPU geometry.
    const auto defaults = FileSys::ProgramMetadata::GetDefault();
    FileSys::ProgramMetadata metadata;
    metadata.LoadManual(kip->Is64Bit(), address_space, defaults.GetMainThreadPriority(),
                        defaults.GetMainThreadCore(), defaults.GetMainThreadStackSize(),
                        defaults.GetTitleID(), defaults.GetFilesystemPermissions(),
                        defaults.GetSystemResourceSize(), defaults.GetKernelCapabilities());

    Kernel::CodeSet codeset;
    if (!BuildKipCodeSet(*kip, codeset)) {
        return {ResultStatus::ErrorBadKIPHeader, {}};
    }

    // TODO: this is bad form of ASLR, it sucks
    std::uintptr_t aslr_offset = ((::Settings::values.rng_seed_enabled.GetValue()
        ? ::Settings::values.rng_seed.GetValue() : Common::Random::Random64(0)) << 12) & 0xfff000;

    // Setup the process code layout
    if (process.LoadFromMetadata(system.Kernel(), metadata, codeset.memory.size(), 0, aslr_offset).IsError()) {
        return {ResultStatus::ErrorNotInitialized, {}};
    }
    const VAddr base_address = GetInteger(process.GetEntryPoint());
    process.LoadModule(system.Kernel(), std::move(codeset), base_address);

    LOG_DEBUG(Loader, "loaded module {} @ {:#x}", kip->GetName(), base_address);

    is_loaded = true;
    return {ResultStatus::Success,
            LoadParameters{kip->GetMainThreadPriority(), kip->GetMainThreadStackSize()}};
}

} // namespace Loader
