// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Diagnostic-only helper: bounded read-only dump of the guest objects around
// a fatal guest fault (queue builder flags, channel info, TSG handle and the
// stack words). Built on PS5 (__PROSPERO__) only, fatal path only.
#if defined(__PROSPERO__)
#include <cstdio>
#include "common/common_types.h"
#include "core/hle/kernel/k_memory_block.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/kernel/svc.h"
#include "core/hle/kernel/svc_types.h"

namespace Eden::GuestFaultDump {

inline bool ReadWord(Kernel::KProcess* process, u64 address, u64& out) {
    try {
        return process->GetMemory().ReadBlock(address, &out, sizeof(out));
    } catch (...) {
        return false;
    }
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

inline void DumpObjects(Kernel::KProcess* process, u64 r19, u64 r21, u64 r22, u64 r24,
                        u64 r25, u64 sp) {
    if (!process) {
        return;
    }
    DumpWindow(process, "x19", r19, 0x180);
    DumpWindow(process, "x21", r21, 0x180);
    DumpWindow(process, "x22", r22, 0x180);
    DumpWindow(process, "x24", r24, 0x80);
    DumpWindow(process, "x25", r25, 0x180);
    DumpWindow(process, "sp", sp, 0x100);
}

} // namespace Eden::GuestFaultDump
#endif
