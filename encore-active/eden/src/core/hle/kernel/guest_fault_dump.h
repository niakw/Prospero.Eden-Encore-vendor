// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Diagnostic-only helper: bounded read-only dump of the guest objects around
// a fatal guest fault (queue builder flags, channel info, TSG handle, the
// stack words and the mapped stack region). Built on PS5 (__PROSPERO__) only,
// fatal path only.
#if defined(__PROSPERO__)
#include <algorithm>
#include <cstdio>
#include <unordered_map>
#include <utility>
#include <vector>
#include "common/common_types.h"
#include "core/hle/kernel/k_memory_block.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/svc.h"
#include "core/hle/kernel/svc_types.h"

namespace Eden::GuestFaultDump {

inline bool ReadBytes(Kernel::KProcess* process, u64 address, void* out, std::size_t size) {
    try {
        return process->GetMemory().ReadBlock(address, out, size);
    } catch (...) {
        return false;
    }
}

inline bool ReadWord(Kernel::KProcess* process, u64 address, u64& out) {
    return ReadBytes(process, address, &out, sizeof(out));
}

inline void DumpWindow(Kernel::KProcess* process, const char* tag, u64 base, u64 size) {
    Kernel::KMemoryInfo mem_info{};
    Kernel::Svc::PageInfo mem_page{};
    u64 first{};
    const bool ok = base >= 0x1000 && (base & 7U) == 0 &&
                    !process->GetPageTable().QueryInfo(&mem_info, &mem_page, base).IsError() &&
                    ReadWord(process, base, first);
    if (!ok) {
        std::fprintf(stderr, "EDEN_GUEST_FAULT_MEM tag=%s base=0x%llx unavailable\n", tag,
                     static_cast<unsigned long long>(base));
        return;
    }
    for (u64 off = 0; off < size; off += 32) {
        u64 w[4]{};
        bool all = true;
        for (u64 k = 0; k < 4 && off + k * 8 < size; ++k) {
            all = ReadWord(process, base + off + k * 8, w[k]) && all;
        }
        std::fprintf(stderr,
                     "EDEN_GUEST_FAULT_MEM tag=%s base=0x%llx off=0x%03llx "
                     "%016llx %016llx %016llx %016llx ok=%d\n",
                     tag, static_cast<unsigned long long>(base),
                     static_cast<unsigned long long>(off),
                     static_cast<unsigned long long>(w[0]),
                     static_cast<unsigned long long>(w[1]),
                     static_cast<unsigned long long>(w[2]),
                     static_cast<unsigned long long>(w[3]), all ? 1 : 0);
    }
}

inline void DumpObjects(Kernel::KProcess* process, u64 r0, u64 r19, u64 r21, u64 r22, u64 r24,
                        u64 r25, u64 sp) {
    if (!process) {
        return;
    }
    DumpWindow(process, "x0", r0, 0x80);
    DumpWindow(process, "x19", r19, 0x180);
    DumpWindow(process, "x21", r21, 0x180);
    DumpWindow(process, "x22", r22, 0x180);
    DumpWindow(process, "x24", r24, 0x80);
    DumpWindow(process, "x25", r25, 0x180);
    DumpWindow(process, "sp", sp, 0x100);
}

// True when the word is the return address of a BL call (checked 4-byte read
// at addr - 4, same mapping). Used only to label the scan candidates.
inline bool IsCallReturn(Kernel::KProcess* process, u64 lr) {
    if (lr < 0x10000 || (lr & 3U) != 0) {
        return false;
    }
    Kernel::KMemoryInfo info{};
    Kernel::Svc::PageInfo page{};
    const u64 site = lr - sizeof(u32);
    if (process->GetPageTable().QueryInfo(&info, &page, site).IsError()) {
        return false;
    }
    if (site < info.m_address || lr - info.m_address > info.m_size) {
        return false;
    }
    u32 opcode{};
    if (!ReadBytes(process, site, &opcode, sizeof(opcode))) {
        return false;
    }
    return (opcode & 0xFC000000U) == 0x94000000U;
}

// Stack margin at the fatal fault only: SP against the bottom of the thread's
// Stack region. SP alone is not enough once it reaches the region bottom: it
// can point at the neighbouring mapping or an unmapped page. The declared
// thread stack top then locates the Stack region with one bounded page-table
// query. Read-only, fatal path only.
inline void DumpStackMargin(Kernel::KProcess* process, u64 stack_top, u64 sp,
                            bool sp_query, u64 sp_start, u64 sp_size, u32 sp_state) {
    if (!process) {
        return;
    }
    constexpr u32 kStackState = static_cast<u32>(Kernel::KMemoryState::Stack);
    bool found = sp_query && sp_state == kStackState;
    const char* source = found ? "sp" : "none";
    u64 region_start = found ? sp_start : 0;
    u64 region_size = found ? sp_size : 0;
    u32 region_state = found ? sp_state : 0;
    if (!found && stack_top > sizeof(u64)) {
        Kernel::KMemoryInfo top_info{};
        Kernel::Svc::PageInfo top_page{};
        const bool top_query =
            !process->GetPageTable().QueryInfo(&top_info, &top_page, stack_top - sizeof(u64))
                 .IsError();
        if (top_query && static_cast<u32>(top_info.m_state) == kStackState) {
            found = true;
            source = "top";
            region_start = static_cast<u64>(top_info.m_address);
            region_size = static_cast<u64>(top_info.m_size);
            region_state = static_cast<u32>(top_info.m_state);
        }
    }
    const u64 region_end = region_start + region_size;
    const bool valid = found && region_size != 0 && region_end > region_start;
    long long margin = 0;
    if (valid) {
        margin = sp >= region_start ? static_cast<long long>(sp - region_start)
                                    : -static_cast<long long>(region_start - sp);
    }
    const int exhausted = valid && sp <= region_start ? 1 : 0;
    std::fprintf(stderr,
                 "EDEN_GUEST_FAULT_STACK_MARGIN sp=0x%llx top=0x%llx source=%s "
                 "region_start=0x%llx region_end=0x%llx region_size=0x%llx "
                 "state=0x%x margin_bytes=%lld exhausted=%d found=%d\n",
                 static_cast<unsigned long long>(sp),
                 static_cast<unsigned long long>(stack_top), source,
                 static_cast<unsigned long long>(region_start),
                 static_cast<unsigned long long>(region_end),
                 static_cast<unsigned long long>(region_size),
                 static_cast<unsigned>(region_state), margin, exhausted, found ? 1 : 0);
}

// One bounded stack scan at the fatal fault only. Prints the thread's own
// user stack top, the x29 frame chain from SP, and the most frequent code-like
// words of the mapped stack region. A repeated return address shows a deep
// recursion and its stride; no continuous tracing and no guest state change.
inline void DumpStackScan(Kernel::KProcess* process, u64 stack_top, u64 sp,
                          u64 sp_region_start, u64 sp_region_size) {
    if (!process) {
        return;
    }
    // Prefer the declared thread stack top: SP may be below the Stack region
    // bottom or inside a neighbouring mapping, so the SP query passed by the
    // caller is not necessarily the thread stack. Fatal path only.
    constexpr u32 kStackState = static_cast<u32>(Kernel::KMemoryState::Stack);
    u64 region_start = sp_region_start;
    u64 region_size = sp_region_size;
    if (stack_top > sizeof(u64)) {
        Kernel::KMemoryInfo top_info{};
        Kernel::Svc::PageInfo top_page{};
        const bool top_query =
            !process->GetPageTable().QueryInfo(&top_info, &top_page, stack_top - sizeof(u64))
                 .IsError();
        if (top_query && static_cast<u32>(top_info.m_state) == kStackState) {
            region_start = static_cast<u64>(top_info.m_address);
            region_size = static_cast<u64>(top_info.m_size);
        }
    }
    std::fprintf(stderr,
                 "EDEN_GUEST_FAULT_THREAD_STACK top=0x%llx sp=0x%llx sp_below_top=0x%llx "
                 "region_start=0x%llx region_size=0x%llx\n",
                 static_cast<unsigned long long>(stack_top),
                 static_cast<unsigned long long>(sp),
                 static_cast<unsigned long long>(stack_top - sp),
                 static_cast<unsigned long long>(region_start),
                 static_cast<unsigned long long>(region_size));
    constexpr u64 kMaxScan = 0x100000;
    const u64 region_end = region_start + region_size;
    if (region_size == 0 || region_size > kMaxScan || region_end < region_start ||
        (region_start & 7U) != 0) {
        std::fprintf(stderr,
                     "EDEN_GUEST_FAULT_STACK_SCAN status=skipped region_start=0x%llx "
                     "region_size=0x%llx\n",
                     static_cast<unsigned long long>(region_start),
                     static_cast<unsigned long long>(region_size));
        return;
    }
    // x29 frame chain from SP (bounded to 24 frames).
    u64 frame = sp;
    for (unsigned i = 0; i < 24; ++i) {
        if (frame < region_start || (frame & 7U) != 0 || frame + 16 > region_end) {
            break;
        }
        u64 next_fp{};
        u64 saved_lr{};
        if (!ReadWord(process, frame, next_fp) || !ReadWord(process, frame + 8, saved_lr)) {
            break;
        }
        std::fprintf(stderr,
                     "EDEN_GUEST_FAULT_FRAME idx=%u at=0x%llx off=0x%llx fp=0x%llx lr=0x%llx\n",
                     i, static_cast<unsigned long long>(frame),
                     static_cast<unsigned long long>(frame - sp),
                     static_cast<unsigned long long>(next_fp),
                     static_cast<unsigned long long>(saved_lr));
        if (next_fp <= frame || next_fp >= region_end || (next_fp & 7U) != 0) {
            break;
        }
        frame = next_fp;
    }
    // Chunked scan of the mapped stack region; count code-like words.
    constexpr u64 kChunk = 0x1000;
    std::unordered_map<u64, u32> counts;
    u64 chunks = 0;
    u64 failed_chunks = 0;
    u64 words = 0;
    u64 code_like = 0;
    for (u64 base = region_start; base < region_end; base += kChunk) {
        alignas(8) u64 buf[kChunk / 8]{};
        const u64 len = std::min<u64>(kChunk, region_end - base);
        ++chunks;
        if (!ReadBytes(process, base, buf, static_cast<std::size_t>(len))) {
            ++failed_chunks;
            continue;
        }
        for (u64 k = 0; k < len / 8; ++k) {
            const u64 w = buf[k];
            ++words;
            if ((w & 3U) == 0 && w >= 0x80000000ULL && w < 0x90000000ULL) {
                ++code_like;
                auto it = counts.find(w);
                if (it != counts.end()) {
                    ++it->second;
                } else if (counts.size() < 32768) {
                    counts.emplace(w, 1);
                }
            }
        }
    }
    std::fprintf(stderr,
                 "EDEN_GUEST_FAULT_STACK_SCAN status=ok chunks=%llu failed_chunks=%llu words=%llu "
                 "code_like=%llu unique=%zu\n",
                 static_cast<unsigned long long>(chunks),
                 static_cast<unsigned long long>(failed_chunks),
                 static_cast<unsigned long long>(words),
                 static_cast<unsigned long long>(code_like), counts.size());
    std::vector<std::pair<u64, u32>> top(counts.begin(), counts.end());
    std::sort(top.begin(), top.end(), [](const auto& a, const auto& b) {
        if (a.second != b.second) {
            return a.second > b.second;
        }
        return a.first > b.first;
    });
    for (std::size_t i = 0; i < top.size() && i < 12; ++i) {
        const u64 value = top[i].first;
        std::fprintf(stderr,
                     "EDEN_GUEST_FAULT_STACK_TOP idx=%zu value=0x%llx count=%u is_call_return=%d\n",
                     i, static_cast<unsigned long long>(value), top[i].second,
                     IsCallReturn(process, value) ? 1 : 0);
    }
}

} // namespace Eden::GuestFaultDump
#endif
