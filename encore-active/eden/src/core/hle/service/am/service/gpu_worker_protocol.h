// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Isolated ABI and allocation ledger for NS2 GPU worker TIPC 211/212/213.
// NO guest handler is registered here. A future native 4-KiB NVDRV backend
// must commit a map only after successful GPU page-table modification.
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <new>
#include <optional>
#include <span>
#include <utility>

#include "core/hle/service/nvdrv/devices/native_gpu_kind.h"

namespace Service::AM::GpuWorkerProtocol {
using U8 = std::uint8_t;
using U32 = std::uint32_t;
using U64 = std::uint64_t;
constexpr U64 PageSize = 0x1000;
constexpr U32 MaxNotifications = 64;
constexpr U32 MaxDevices = 256;
constexpr std::size_t MaxMappings = 4096;

constexpr U64 Pair(U32 lo, U32 hi) {
    return U64{lo} | (U64{hi} << 32);
}
constexpr bool Aligned(U64 number) { return (number & (PageSize - 1)) == 0; }
constexpr std::optional<U64> RangeSize(U64 begin, U64 end) {
    // Inclusive end. A wrapped end+1 must never become a zero-size mapping.
    if (!Aligned(begin) || end < begin || end == std::numeric_limits<U64>::max())
        return {};
    const U64 size = end - begin + 1;
    if (!size || !Aligned(size) || (size >> 12) > std::numeric_limits<U32>::max())
        return {};
    return size;
}

struct SparseBatchCommand {
    U32 address_space{};
    U32 notification{};
    U64 header_count{};
    U8 sync{};
};
// Worker TIPC 216: words 8-9 are an SDK header count/marker, which may be
// 1 even for an A-buffer with several 40-byte remap entries (Lichii and
// EglantinePS5). Never derive the actual remap count from these words.
// Keep header validation separate from the bounded buffer-derived count.
inline std::optional<SparseBatchCommand> DecodeSparseBatch(
    std::span<const U32> packet) {
    if (packet.size() != 15 || packet[0] != 0x011000e8U || packet[1] != 7 ||
        !packet[10] || packet[14] >= MaxNotifications ||
        (packet[13] & 0xff) > 1)
        return {};
    const U64 header_count = Pair(packet[8], packet[9]);
    if (!header_count || header_count > 256 || Pair(packet[11], packet[12]) != 40)
        return {};
    return SparseBatchCommand{packet[10], packet[14], header_count,
                              static_cast<U8>(packet[13] & 0xff)};
}

// A contains one or more 40-byte remaps. B reports selected kinds, but is
// optional. The observed header marker is 1, even for multiple A entries;
// preserve legacy callers that provided the actual count in the header.
[[nodiscard]] constexpr std::optional<std::size_t> DecodeSparseBufferCount(
    const SparseBatchCommand& request, bool has_a, std::size_t a_bytes,
    bool has_b, std::size_t b_bytes) {
    constexpr std::size_t EntryBytes = 40;
    constexpr std::size_t MaxEntries = 256;
    if (!has_a || !a_bytes || a_bytes % EntryBytes != 0)
        return {};
    const auto count = a_bytes / EntryBytes;
    if (count > MaxEntries ||
        (request.header_count != 1 && request.header_count != count) ||
        (has_b && b_bytes < count))
        return {};
    return count;
}

struct Map4K {
    U32 address_space{};
    U32 memory{};
    U32 device{};
    U32 notification{};
    U64 address{};
    U64 size{};
    U64 memory_offset{};
    U8 selected_kind{};
    U8 backend_kind{};
    U8 cache{};
    U8 sync{};
};
struct Unmap4K {
    U32 address_space{};
    U32 notification{};
    U64 address{};
    U64 size{};
    U8 sync{};
};
struct Modify4K {
    U32 address_space{};
    U32 notification{};
    U64 address{};
    U64 size{};
    U8 selected_kind{};
    U8 backend_kind{};
    U8 sync{};
};

// SDK TIPC byte parameters can carry arbitrary high padding bits.
// Mirror upstream's low-byte handling without accepting invalid payloads.
inline std::optional<Map4K> DecodeMap(std::span<const U32> packet) {
    if (packet.size() != 18 || packet[0] != 0xe3 || packet[1] != 16 ||
        !packet[2] || !packet[7] || !(packet[15] & 0xff) ||
        packet[17] >= MaxNotifications || (packet[10] & 0xff) != 0 ||
        (packet[11] & 0xff) > 1 || (packet[14] & 0xff) != 0 ||
        (packet[16] & 0xff) > 1)
        return {};
    const U64 begin = Pair(packet[3], packet[4]);
    const auto size = RangeSize(begin, Pair(packet[5], packet[6]));
    const U64 offset = Pair(packet[8], packet[9]);
    if (!size || !Aligned(offset) || offset > std::numeric_limits<U64>::max() - *size)
        return {};
    const auto kind = Nvidia::Devices::SelectNativeMemoryKind(
        static_cast<U8>(packet[12]), static_cast<U8>(packet[13]));
    if (!kind) return {};
    return Map4K{
        packet[2], packet[7], packet[15] & 0xff, packet[17],
        begin, *size, offset, kind->selected, kind->backend,
        static_cast<U8>(packet[11]), static_cast<U8>(packet[16])};
}
inline std::optional<Unmap4K> DecodeUnmap(std::span<const U32> packet) {
    if (packet.size() != 9 || packet[0] != 0xe5 || packet[1] != 7 ||
        !packet[2] || (packet[7] & 0xff) > 1 || packet[8] >= MaxNotifications)
        return {};
    const U64 begin = Pair(packet[3], packet[4]);
    const auto size = RangeSize(begin, Pair(packet[5], packet[6]));
    if (!size) return {};
    return Unmap4K{packet[2], packet[8], begin, *size,
                   static_cast<U8>(packet[7])};
}
inline std::optional<Modify4K> DecodeModify(std::span<const U32> packet) {
    if (packet.size() != 11 || packet[0] != 0xe4 || packet[1] != 9 ||
        !packet[2] || (packet[9] & 0xff) > 1 || packet[10] >= MaxNotifications)
        return {};
    const U64 begin = Pair(packet[3], packet[4]);
    const auto size = RangeSize(begin, Pair(packet[5], packet[6]));
    if (!size) return {};
    const auto kind = Nvidia::Devices::SelectNativeMemoryKind(
        static_cast<U8>(packet[7]), static_cast<U8>(packet[8]));
    if (!kind) return {};
    return Modify4K{packet[2], packet[10], begin, *size, kind->selected,
                    kind->backend, static_cast<U8>(packet[9])};
}

// Sparse region teardown shares the normal unmap ABI except for the TIPC ID.
inline std::optional<Unmap4K> DecodeReleaseSparse(std::span<const U32> packet) {
    if (packet.size() != 9 || packet[0] != 0xe7) return {};
    std::array<U32, 9> normalized{};
    for (std::size_t i = 0; i < normalized.size(); ++i) normalized[i] = packet[i];
    normalized[0] = 0xe5;
    return DecodeUnmap(normalized);
}

struct Mapping {
    U32 address_space{};
    U32 memory{};
    U32 device{};
    U64 address{};
    U64 size{};
    U8 selected_kind{};
    U8 backend_kind{};
    bool sparse{};
    U8 sparse_page_shift{12}; // Preserves guest 4K vs 64K remap granularity.
};

enum class LedgerStatus {
    Success,
    Invalid,
    Overlap,
    NotFound,
    OutOfResource,
};

// The ledger never executes GPU commands. PrepareMapped/PrepareSparse may
// allocate a CPU map node; CommitPrepared must not allocate once the driver
// has published its GMMU mapping. All callbacks run under the worker lock.
class MappingLedger {
public:
    using Pending = std::map<std::pair<U32, U64>, Mapping>;
    // Stage a real map node before the GPU driver modifies GMMU. std::map
    // merge transfers that node without a new allocation at the commit.
    // Callers hold the same worker lock throughout prepare/map/commit.
    LedgerStatus PrepareMapped(const Map4K& request, Pending& pending) const {
        if (!pending.empty()) return LedgerStatus::Invalid;
        const auto status = CanMap(request);
        if (status != LedgerStatus::Success) return status;
        try {
            pending.emplace(std::make_pair(request.address_space, request.address),
                Mapping{request.address_space, request.memory, request.device,
                        request.address, request.size, request.selected_kind,
                        request.backend_kind});
        } catch (const std::bad_alloc&) {
            return LedgerStatus::OutOfResource;
        }
        return LedgerStatus::Success;
    }
    LedgerStatus PrepareSparse(U32 as, U32 device, U64 address,
                               U64 size, Pending& pending, U8 page_shift = 12) const {
        if (!pending.empty()) return LedgerStatus::Invalid;
        const auto status = CanReserveSparse(as, device, address, size, page_shift);
        if (status != LedgerStatus::Success) return status;
        try {
            pending.emplace(std::make_pair(as, address),
                            Mapping{as, 0, device, address, size, 0, 0, true, page_shift});
        } catch (const std::bad_alloc&) {
            return LedgerStatus::OutOfResource;
        }
        return LedgerStatus::Success;
    }
    // MKW can recreate a sparse region at the SAME start VA with a larger
    // extent without sending 215 first. Stage the replacement node before
    // the caller destructively retires the old GMMU owner. Only that exact
    // sparse start may be replaced; every unrelated overlap stays rejected.
    [[nodiscard]] std::optional<Mapping> ExactSparse(U32 as, U64 address) const {
        const auto it = mappings.find({as, address});
        if (it == mappings.end() || !it->second.sparse) return std::nullopt;
        return it->second;
    }
    LedgerStatus PrepareSparseReplacingExact(U32 as, U32 device, U64 address,
                                             U64 size, Pending& pending,
                                             U8 page_shift = 12) const {
        if (!pending.empty()) return LedgerStatus::Invalid;
        if ((page_shift != 12 && page_shift != 16) || !as || !device ||
            device >= MaxDevices || !size ||
            ((address | size) & ((U64{1} << page_shift) - 1)) ||
            address > std::numeric_limits<U64>::max() - size ||
            (size >> 12) > std::numeric_limits<U32>::max())
            return LedgerStatus::Invalid;
        const auto exact = mappings.find({as, address});
        if (exact == mappings.end() || !exact->second.sparse)
            return LedgerStatus::NotFound;
        auto next = exact;
        ++next;
        if (next != mappings.end() && next->first.first == as &&
            next->second.address - address < size)
            return LedgerStatus::Overlap;
        if (exact != mappings.begin()) {
            const auto previous = std::prev(exact);
            if (previous->first.first == as &&
                address - previous->second.address < previous->second.size)
                return LedgerStatus::Overlap;
        }
        try {
            pending.emplace(std::make_pair(as, address),
                            Mapping{as, 0, device, address, size, 0, 0, true, page_shift});
        } catch (const std::bad_alloc&) {
            return LedgerStatus::OutOfResource;
        }
        return LedgerStatus::Success;
    }
    LedgerStatus CommitPrepared(Pending& pending) {
        if (pending.size() != 1) return LedgerStatus::Invalid;
        const auto& staged = pending.begin()->second;
        const auto status = staged.sparse
            ? CanReserveSparse(staged.address_space, staged.device,
                               staged.address, staged.size, staged.sparse_page_shift)
            : CanMap(Map4K{staged.address_space, staged.memory,
                           staged.device, 0, staged.address,
                           staged.size, 0, staged.selected_kind,
                           staged.backend_kind});
        if (status != LedgerStatus::Success) return status;
        mappings.merge(pending);
        return pending.empty() ? LedgerStatus::Success : LedgerStatus::Overlap;
    }
    LedgerStatus CanMap(const Map4K& request) const {
        if (!request.address_space || !request.memory || !request.device ||
            request.device >= MaxDevices || !request.size ||
            !Aligned(request.address) || !Aligned(request.size) ||
            !Aligned(request.memory_offset) ||
            request.address > std::numeric_limits<U64>::max() - request.size ||
            request.memory_offset > std::numeric_limits<U64>::max() - request.size)
            return LedgerStatus::Invalid;
        if (mappings.size() >= MaxMappings) return LedgerStatus::OutOfResource;
        const auto next = mappings.lower_bound({request.address_space, request.address});
        if (next != mappings.end() && next->first.first == request.address_space &&
            next->second.address - request.address < request.size)
            return LedgerStatus::Overlap;
        if (next != mappings.begin()) {
            const auto previous = std::prev(next);
            if (previous->first.first == request.address_space &&
                request.address - previous->second.address < previous->second.size)
                return LedgerStatus::Overlap;
        }
        return LedgerStatus::Success;
    }
    LedgerStatus RecordMapped(const Map4K& request) {
        const auto result = CanMap(request);
        if (result != LedgerStatus::Success) return result;
        const Mapping mapping{request.address_space, request.memory, request.device,
                              request.address, request.size, request.selected_kind,
                              request.backend_kind};
        try {
            mappings.emplace(std::make_pair(request.address_space, request.address), mapping);
        } catch (const std::bad_alloc&) {
            return LedgerStatus::OutOfResource;
        }
        return LedgerStatus::Success;
    }
    LedgerStatus CanUnmap(const Unmap4K& request) const {
        if (!request.size || !Aligned(request.address) || !Aligned(request.size))
            return LedgerStatus::Invalid;
        const auto it = mappings.find({request.address_space, request.address});
        return it != mappings.end() && !it->second.sparse &&
               it->second.size == request.size
            ? LedgerStatus::Success : LedgerStatus::NotFound;
    }
    LedgerStatus RecordUnmapped(const Unmap4K& request) {
        const auto result = CanUnmap(request);
        if (result != LedgerStatus::Success) return result;
        mappings.erase({request.address_space, request.address});
        return LedgerStatus::Success;
    }
    LedgerStatus CanModify(const Modify4K& request) const {
        if (!request.size || !Aligned(request.address) || !Aligned(request.size) ||
            request.address > std::numeric_limits<U64>::max() - request.size)
            return LedgerStatus::Invalid;
        auto next = mappings.upper_bound({request.address_space, request.address});
        if (next == mappings.begin()) return LedgerStatus::NotFound;
        --next;
        const Mapping& m = next->second;
        if (m.sparse || m.address_space != request.address_space ||
            request.address < m.address || request.address - m.address >= m.size ||
            request.size > m.size - (request.address - m.address))
            return LedgerStatus::NotFound;
        return LedgerStatus::Success;
    }
    LedgerStatus CanReserveSparse(U32 as, U32 device, U64 address, U64 size,
                                  U8 page_shift = 12) const {
        if ((page_shift != 12 && page_shift != 16) || !as || !device ||
            device >= MaxDevices || !size ||
            ((address | size) & ((U64{1} << page_shift) - 1)) ||
            address > std::numeric_limits<U64>::max() - size ||
            (size >> 12) > std::numeric_limits<U32>::max())
            return LedgerStatus::Invalid;
        return CanMap(Map4K{as, 1, device, 0, address, size, 0});
    }
    LedgerStatus RecordSparse(U32 as, U32 device, U64 address, U64 size,
                              U8 page_shift = 12) {
        const auto status = CanReserveSparse(as, device, address, size, page_shift);
        if (status != LedgerStatus::Success) return status;
        try {
            mappings.emplace(std::make_pair(as, address),
                             Mapping{as, 0, device, address, size, 0, 0, true, page_shift});
        } catch (const std::bad_alloc&) {
            return LedgerStatus::OutOfResource;
        }
        return LedgerStatus::Success;
    }
    LedgerStatus CanReleaseSparse(U32 as, U64 address, U64 size) const {
        if (!as || !size || !Aligned(address) || !Aligned(size)) return LedgerStatus::Invalid;
        const auto it = mappings.find({as, address});
        if (it == mappings.end() || !it->second.sparse || it->second.size != size)
            return LedgerStatus::NotFound;
        return LedgerStatus::Success;
    }
    LedgerStatus RecordReleasedSparse(U32 as, U64 address, U64 size) {
        const auto status = CanReleaseSparse(as, address, size);
        if (status != LedgerStatus::Success) return status;
        mappings.erase({as, address});
        return LedgerStatus::Success;
    }
    // The batch may replace mappings only inside an existing sparse region,
    // and never within a normal 211 mapping or across two regions.
    [[nodiscard]] bool ContainsSparse(U32 as, U64 address, U64 size,
                                      U8 page_shift = 12) const {
        if ((page_shift != 12 && page_shift != 16) ||
            !as || !size || !Aligned(address) || !Aligned(size) ||
            address > std::numeric_limits<U64>::max() - size)
            return false;
        auto it = mappings.upper_bound({as, address});
        if (it == mappings.begin()) return false;
        --it;
        const auto& entry = it->second;
        return entry.sparse && entry.address_space == as &&
               entry.sparse_page_shift == page_shift &&
               ((address | size) & ((U64{1} << page_shift) - 1)) == 0 &&
               address >= entry.address &&
               address - entry.address < entry.size &&
               size <= entry.size - (address - entry.address);
    }
    // Worker 211 always maps 4-KiB intervals. It may target a subrange of an
    // already reserved 214 sparse VA even when that reservation was created
    // with a 64-KiB remap granule. Do not confuse containment with the stricter
    // 216 page-size contract below.
    [[nodiscard]] std::optional<U8> SparseReservationPageShift(
        U32 as, U64 address, U64 size) const {
        if (!as || !size || !Aligned(address) || !Aligned(size) ||
            address > std::numeric_limits<U64>::max() - size)
            return std::nullopt;
        auto it = mappings.upper_bound({as, address});
        if (it == mappings.begin()) return std::nullopt;
        --it;
        const auto& entry = it->second;
        if (!entry.sparse || entry.address_space != as ||
            address < entry.address || address - entry.address >= entry.size ||
            size > entry.size - (address - entry.address))
            return std::nullopt;
        return entry.sparse_page_shift;
    }

    // A 216 packet carries no page shift. Determine it exclusively from the
    // already admitted sparse reservation, including alignment and bounds.
    [[nodiscard]] std::optional<U8> SparsePageShift(U32 as, U64 address, U64 size) const {
        if (ContainsSparse(as, address, size, 12)) return U8{12};
        if (ContainsSparse(as, address, size, 16)) return U8{16};
        return std::nullopt;
    }
    [[nodiscard]] std::size_t Count() const { return mappings.size(); }
    [[nodiscard]] const auto& Mappings() const { return mappings; }
private:
    Pending mappings;
};
} // namespace Service::AM::GpuWorkerProtocol
