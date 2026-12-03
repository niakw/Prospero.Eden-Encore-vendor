// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2019 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstddef>
#include <cstring>
#include <utility>

#include "common/string_util.h"
#include "core/file_sys/kernel_executable.h"
#include "core/file_sys/vfs/vfs_offset.h"
#include "core/loader/loader.h"

namespace FileSys {

constexpr u32 INI_MAX_KIPS = 0x50;

namespace {
bool DecompressBLZ(std::vector<u8>& data, std::size_t expected_size) {
    if (data.size() < 0xC)
        return {};

    const auto data_size = data.size() - 0xC;

    u32 compressed_size{};
    u32 init_index{};
    u32 additional_size{};
    std::memcpy(&compressed_size, data.data() + data_size, sizeof(u32));
    std::memcpy(&init_index, data.data() + data_size + 0x4, sizeof(u32));
    std::memcpy(&additional_size, data.data() + data_size + 0x8, sizeof(u32));

    if (compressed_size > data.size() || init_index < 0xC ||
        init_index > compressed_size || expected_size < data.size() ||
        additional_size != expected_size - data.size()) {
        return false;
    }

    const auto start_offset = data.size() - compressed_size;
    data.resize(expected_size);

    std::size_t index = compressed_size - init_index;
    std::size_t out_index = expected_size - start_offset;

    while (out_index > 0) {
        if (index == 0) {
            return false;
        }
        --index;
        auto control = data[index + start_offset];
        for (size_t i = 0; i < 8; ++i) {
            if (((control << i) & 0x80) > 0) {
                if (index < 2) {
                    return false;
                }
                index -= 2;
                std::size_t segment_offset =
                    data[index + start_offset] | data[index + start_offset + 1] << 8;
                std::size_t segment_size = ((segment_offset >> 12) & 0xF) + 3;
                segment_offset &= 0xFFF;
                segment_offset += 3;

                if (out_index < segment_size)
                    segment_size = out_index;

                if (out_index < segment_size) {
                    return false;
                }

                out_index -= segment_size;

                for (size_t j = 0; j < segment_size; ++j) {
                    if (out_index + j + segment_offset + start_offset >= data.size()) {
                        return false;
                    }
                    data[out_index + j + start_offset] =
                        data[out_index + j + segment_offset + start_offset];
                }
            } else {
                if (index == 0) {
                    return false;
                }
                --out_index;
                --index;
                data[out_index + start_offset] = data[index + start_offset];
            }

            if (out_index == 0)
                break;
        }
    }

    return true;
}
} // Anonymous namespace

KIP::KIP(const VirtualFile& file) : status(Loader::ResultStatus::Success) {
    if (file == nullptr) {
        status = Loader::ResultStatus::ErrorNullFile;
        return;
    }

    if (file->GetSize() < sizeof(KIPHeader) || file->ReadObject(&header) != sizeof(KIPHeader)) {
        status = Loader::ResultStatus::ErrorBadKIPHeader;
        return;
    }

    if (header.magic != Common::MakeMagic('K', 'I', 'P', '1')) {
        status = Loader::ResultStatus::ErrorBadKIPHeader;
        return;
    }

    // A 64-bit address space requires a 64-bit executable.
    if (Is39BitAddressSpace() && !Is64Bit()) {
        status = Loader::ResultStatus::ErrorBadKIPHeader;
        return;
    }

    u64 offset = sizeof(KIPHeader);
    for (std::size_t i = 0; i < header.sections.size(); ++i) {
        const auto stored = std::size_t(header.sections[i].compressed_size);
        const auto expected = std::size_t(header.sections[i].decompressed_size);
        const bool compressed = i < 3 && (header.flags & (1U << i)) != 0;
        if (offset > file->GetSize() || stored > file->GetSize() - offset ||
            (!compressed && stored > expected)) {
            status = Loader::ResultStatus::ErrorBadKIPHeader;
            return;
        }
        // The BSS has no stored payload. BuildKipCodeSet zero-fills it in
        // the final image; keeping another full copy here wastes host memory.
        if (i == 3 && stored == 0) {
            continue;
        }
        auto bytes = file->ReadBytes(stored, offset);
        if (bytes.size() != stored) {
            status = Loader::ResultStatus::ErrorBadKIPHeader;
            return;
        }
        offset += stored;

        // KIP1 compression is declared by the segment flags, not by comparing
        // stored and virtual sizes. Uncompressed sections may include zero fill.
        if (compressed && (stored != 0 || expected != 0)) {
            if (!DecompressBLZ(bytes, expected)) {
                status = Loader::ResultStatus::ErrorBLZDecompressionFailed;
                return;
            }
        } else {
            bytes.resize(expected);
        }
        decompressed_sections[i] = std::move(bytes);
    }
}

Loader::ResultStatus KIP::GetStatus() const {
    return status;
}

std::string KIP::GetName() const {
    return Common::StringFromFixedZeroTerminatedBuffer(header.name.data(), header.name.size());
}

u64 KIP::GetTitleID() const {
    return header.title_id;
}

std::vector<u8> KIP::GetSectionDecompressed(u8 index) const {
    if (index == 3 && status == Loader::ResultStatus::Success &&
        header.sections[3].compressed_size == 0) {
        return std::vector<u8>(header.sections[3].decompressed_size);
    }
    return decompressed_sections[index];
}

bool KIP::Is64Bit() const {
    return (header.flags & 0x8) != 0;
}

bool KIP::Is39BitAddressSpace() const {
    return (header.flags & 0x10) != 0;
}

bool KIP::IsService() const {
    return (header.flags & 0x20) != 0;
}

std::vector<u32> KIP::GetKernelCapabilities() const {
    return std::vector<u32>(header.capabilities.begin(), header.capabilities.end());
}

s32 KIP::GetMainThreadPriority() const {
    return static_cast<s32>(header.main_thread_priority);
}

u32 KIP::GetMainThreadStackSize() const {
    return header.sections[1].attribute;
}

u32 KIP::GetMainThreadCpuCore() const {
    return header.default_core;
}

std::span<const u8> KIP::GetTextSection() const {
    return decompressed_sections[0];
}

std::span<const u8> KIP::GetRODataSection() const {
    return decompressed_sections[1];
}

std::span<const u8> KIP::GetDataSection() const {
    return decompressed_sections[2];
}

u32 KIP::GetTextOffset() const {
    return header.sections[0].offset;
}

u32 KIP::GetRODataOffset() const {
    return header.sections[1].offset;
}

u32 KIP::GetDataOffset() const {
    return header.sections[2].offset;
}

u32 KIP::GetBSSSize() const {
    return header.sections[3].decompressed_size;
}

u32 KIP::GetBSSOffset() const {
    return header.sections[3].offset;
}

u64 KIP::GetStoredSize() const {
    u64 size = sizeof(KIPHeader);
    for (const auto& section : header.sections) {
        size += u64(section.compressed_size);
    }
    return size;
}

INI::INI(const VirtualFile& file) : status(Loader::ResultStatus::Success) {
    if (!file || file->GetSize() < sizeof(INIHeader) ||
        file->ReadObject(&header) != sizeof(INIHeader)) {
        status = Loader::ResultStatus::ErrorBadINIHeader;
        return;
    }

    if (header.magic != Common::MakeMagic('I', 'N', 'I', '1') ||
        header.size < sizeof(INIHeader) || header.size > file->GetSize()) {
        status = Loader::ResultStatus::ErrorBadINIHeader;
        return;
    }

    if (header.kip_count > INI_MAX_KIPS) {
        status = Loader::ResultStatus::ErrorINITooManyKIPs;
        return;
    }

    const u64 end = header.size;
    u64 offset = sizeof(INIHeader);
    std::vector<KIP> parsed;
    for (std::size_t i = 0; i < header.kip_count; ++i) {
        if (end - offset < sizeof(KIPHeader)) {
            status = Loader::ResultStatus::ErrorBadINIHeader;
            return;
        }
        const auto kip_file = std::make_shared<OffsetVfsFile>(file, end - offset, offset);
        KIP kip(kip_file);
        if (kip.GetStatus() != Loader::ResultStatus::Success) {
            status = kip.GetStatus();
            return;
        }
        const u64 stored_size = kip.GetStoredSize();
        if (stored_size > end - offset) {
            status = Loader::ResultStatus::ErrorBadINIHeader;
            return;
        }
        offset += stored_size;
        parsed.push_back(std::move(kip));
    }
    kips = std::move(parsed);
}

Loader::ResultStatus INI::GetStatus() const {
    return status;
}

const std::vector<KIP>& INI::GetKIPs() const {
    return kips;
}

} // namespace FileSys
