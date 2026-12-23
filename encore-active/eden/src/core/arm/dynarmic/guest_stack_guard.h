// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>

namespace Core::GuestStackGuard {

// A stack access can only touch the guard page when it is close to the
// current guest SP. Keep this window bounded: normal heap/global accesses are
// rejected with one comparison and never query the page table.
inline constexpr std::uint64_t kWindow = 0x10000;

inline bool MayTouchGuard(std::uint64_t address, std::size_t size,
                          std::uint64_t stack_pointer) {
    if (size == 0 || size > kWindow) {
        return false;
    }
    const std::uint64_t end = address + size;
    if (end < address) {
        return false;
    }
    // Pre-index writeback can update SP before the memory callback, so accept
    // a guard access on either side of SP within the same bounded window.
    if (address < stack_pointer) {
        return stack_pointer - address <= kWindow;
    }
    return address - stack_pointer <= kWindow;
}

} // namespace Core::GuestStackGuard
