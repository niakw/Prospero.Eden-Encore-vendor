#include <bit>
#include <atomic>
#include <limits>
// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/settings.h"
#include "core/arm/debug.h"
#include "core/arm/dynarmic/arm_dynarmic.h"
#include "core/arm/dynarmic/arm_dynarmic_64.h"
#include "core/arm/dynarmic/dynarmic_exclusive_monitor.h"
#include "core/core_timing.h"
#ifdef EDEN_NS2_GUEST_COUNTER
#include "encore/guest_counter_policy.h"
#endif
#include "core/hle/kernel/k_process.h"

namespace Core {

using namespace Common::Literals;

DynarmicCallbacks64::DynarmicCallbacks64(ArmDynarmic64& parent, Kernel::KProcess* process)
    : m_parent{parent}, m_memory(process->GetMemory())
    , m_process(process), m_debugger_enabled{parent.m_system.DebuggerEnabled()}
    , m_check_memory_access{m_debugger_enabled || !Settings::values.cpuopt_ignore_memory_aborts.GetValue()}
{}

u8 DynarmicCallbacks64::MemoryRead8(u64 vaddr) {
    if (!CheckMemoryAccess(vaddr, 1, Kernel::DebugWatchpointType::Read)) {
        return 0;
    }
    return m_memory.Read8(vaddr);
}
u16 DynarmicCallbacks64::MemoryRead16(u64 vaddr) {
    if (!CheckMemoryAccess(vaddr, 2, Kernel::DebugWatchpointType::Read)) {
        return 0;
    }
    return m_memory.Read16(vaddr);
}
u32 DynarmicCallbacks64::MemoryRead32(u64 vaddr) {
    if (!CheckMemoryAccess(vaddr, 4, Kernel::DebugWatchpointType::Read)) {
        return 0;
    }
    return m_memory.Read32(vaddr);
}
u64 DynarmicCallbacks64::MemoryRead64(u64 vaddr) {
    if (vaddr < 0x1000 && !m_memory.IsValidVirtualAddressRange(vaddr, 8)) {
        // First real guest fault, before the generic memory fallback returns
        // zero. The normal native G11 JIT already checks the returned
        // memory-access admission; retain its semantics on the Linux owner.
        static std::atomic_flag first_fault = ATOMIC_FLAG_INIT;
        if (!first_fault.test_and_set(std::memory_order_relaxed)) {
            LOG_ERROR(Core_ARM,
                      "EDEN_GUEST_FIRST_UNMAPPED_READ core={} pc={:#016x} lr={:#016x} sp={:#016x} address={:#x} bytes=8",
                      m_parent.m_core_index, m_parent.m_jit->GetPC(),
                      m_parent.m_jit->GetRegister(30), m_parent.m_jit->GetSP(), vaddr);
        }
    }
    if (!CheckMemoryAccess(vaddr, 8, Kernel::DebugWatchpointType::Read)) {
        return 0;
    }
    const u64 result = m_memory.Read64(vaddr);
#ifndef PS5_NATIVE
    // Record the *reader* of libnx's legacy slot, not just the later NULL
    // crash. This is the only guest VA needed for this NS1 experiment.
    const u64 tls = m_parent.m_cb->m_tpidrro_el0;
    if (tls && tls <= std::numeric_limits<u64>::max() - 0x108 &&
        vaddr == tls + 0x108) {
        static std::atomic_uint32_t reads{};
        if (reads.fetch_add(1, std::memory_order_relaxed) < 4) {
            LOG_ERROR(Core_ARM,
                      "EDEN_NS1_TLS_SLOT_READ tls={:#x} slot={:#x} value={:#x} "
                      "pc={:#x} w0={:#x} program={:#x} switch2={}",
                      tls, vaddr, result, m_parent.m_jit->GetPC(),
                      m_parent.m_jit->GetRegister(0) & 0xffffffff,
                      m_process->GetProgramId(), m_process->IsSwitch2());
        }
    }
#endif
    return result;
}
Dynarmic::A64::Vector DynarmicCallbacks64::MemoryRead128(u64 vaddr) {
    if (!CheckMemoryAccess(vaddr, 16, Kernel::DebugWatchpointType::Read)) {
        return {};
    }
    return {m_memory.Read64(vaddr), m_memory.Read64(vaddr + 8)};
}

std::optional<u32> DynarmicCallbacks64::MemoryReadCode(u64 vaddr) {
    if (!m_memory.IsValidVirtualAddressRange(vaddr, sizeof(u32)))
        return std::nullopt;
    auto const aligned_vaddr = vaddr & ~Core::Memory::YUZU_PAGEMASK;
    if (last_code_addr != aligned_vaddr) {
        m_memory.ReadBlock(aligned_vaddr, &cached_code_page, sizeof(cached_code_page));
        last_code_addr = aligned_vaddr;
    }
    return cached_code_page.inst[(vaddr & Core::Memory::YUZU_PAGEMASK) / sizeof(u32)];
}

void DynarmicCallbacks64::MemoryWrite8(u64 vaddr, u8 value) {
    if (CheckMemoryAccess(vaddr, 1, Kernel::DebugWatchpointType::Write)) {
        m_memory.Write8(vaddr, value);
    }
}
void DynarmicCallbacks64::MemoryWrite16(u64 vaddr, u16 value) {
    if (CheckMemoryAccess(vaddr, 2, Kernel::DebugWatchpointType::Write)) {
        m_memory.Write16(vaddr, value);
    }
}
void DynarmicCallbacks64::MemoryWrite32(u64 vaddr, u32 value) {
#ifndef PS5_NATIVE
    const u64 tls = m_parent.m_cb->m_tpidrro_el0;
    if (tls && tls <= std::numeric_limits<u64>::max() - 0x108 &&
        vaddr == tls + 0x108) {
        static std::atomic_uint32_t writes32{};
        if (writes32.fetch_add(1, std::memory_order_relaxed) < 4) {
            LOG_ERROR(Core_ARM, "EDEN_NS1_TLS_GUEST_WRITE32 slot={:#x} value={:#x} pc={:#x}",
                      vaddr, value, m_parent.m_jit->GetPC());
        }
    }
#endif
    if (CheckMemoryAccess(vaddr, 4, Kernel::DebugWatchpointType::Write)) {
        m_memory.Write32(vaddr, value);
    }
}
void DynarmicCallbacks64::MemoryWrite64(u64 vaddr, u64 value) {
#ifndef PS5_NATIVE
    const u64 tls_slot = m_parent.m_cb->m_tpidrro_el0;
    if (tls_slot && tls_slot <= std::numeric_limits<u64>::max() - 0x108 &&
        vaddr == tls_slot + 0x108) {
        static std::atomic_uint32_t writes64{};
        if (writes64.fetch_add(1, std::memory_order_relaxed) < 4) {
            LOG_ERROR(Core_ARM, "EDEN_NS1_TLS_GUEST_WRITE64 slot={:#x} value={:#x} pc={:#x}",
                      vaddr, value, m_parent.m_jit->GetPC());
        }
    }
    // A real SwitchGDX/NRO can first corrupt its state by writing a
    // low, unbacked pointer (0x1103f0) long before the later null-branch
    // symptom. Capture the producer PC exactly once per process on Linux;
    // do not manufacture a mapping or turn a missing page into success.
    if (vaddr < 0x200000 && !m_memory.IsValidVirtualAddressRange(vaddr, 8)) {
        static std::atomic_flag first_low_write = ATOMIC_FLAG_INIT;
        if (!first_low_write.test_and_set(std::memory_order_relaxed)) {
            LOG_ERROR(Core_ARM,
                      "EDEN_GUEST_FIRST_UNMAPPED_WRITE core={} pc={:#016x} lr={:#016x} "
                      "sp={:#016x} address={:#x} bytes=8 value={:#016x} "
                      "x0={:#016x} x1={:#016x}",
                      m_parent.m_core_index, m_parent.m_jit->GetPC(),
                      m_parent.m_jit->GetRegister(30), m_parent.m_jit->GetSP(),
                      vaddr, value, m_parent.m_jit->GetRegister(0),
                      m_parent.m_jit->GetRegister(1));
            // Preserve the actual AArch64 instruction neighborhood and the
            // producer's registers. Three independent SwitchGDX guests store
            // via x0=0x1103e0; the call-site address alone cannot distinguish
            // an allocator/SVC contract fault from a guest pointer truncation.
            // One snapshot per Linux process; never map an invalid guest page.
            const u64 guest_pc = m_parent.m_jit->GetPC();
            const u64 entry = GetInteger(m_process->GetEntryPoint());
            const auto code = [&](u64 address) -> u32 {
                return m_memory.IsValidVirtualAddressRange(address, sizeof(u32))
                           ? m_memory.Read32(address)
                           : 0;
            };
            LOG_ERROR(Core_ARM,
                      "EDEN_GUEST_LOW_WRITE_CODE entry={:#016x} pc_offset={:#x} "
                      "m16={:#010x} m12={:#010x} m8={:#010x} m4={:#010x} "
                      "at={:#010x} p4={:#010x} p8={:#010x}",
                      entry, guest_pc >= entry ? guest_pc - entry : 0,
                      guest_pc >= 16 ? code(guest_pc - 16) : 0,
                      guest_pc >= 12 ? code(guest_pc - 12) : 0,
                      guest_pc >= 8 ? code(guest_pc - 8) : 0,
                      guest_pc >= 4 ? code(guest_pc - 4) : 0,
                      code(guest_pc), code(guest_pc + 4), code(guest_pc + 8));
            LOG_ERROR(Core_ARM,
                      "EDEN_GUEST_LOW_WRITE_REGS x2={:#016x} x3={:#016x} "
                      "x4={:#016x} x5={:#016x} x6={:#016x} x7={:#016x} "
                      "x8={:#016x} x9={:#016x} x10={:#016x} x11={:#016x} "
                      "x12={:#016x} x13={:#016x} x14={:#016x} x15={:#016x} "
                      "x19={:#016x} x20={:#016x} x21={:#016x}",
                      m_parent.m_jit->GetRegister(2), m_parent.m_jit->GetRegister(3),
                      m_parent.m_jit->GetRegister(4), m_parent.m_jit->GetRegister(5),
                      m_parent.m_jit->GetRegister(6), m_parent.m_jit->GetRegister(7),
                      m_parent.m_jit->GetRegister(8), m_parent.m_jit->GetRegister(9),
                      m_parent.m_jit->GetRegister(10), m_parent.m_jit->GetRegister(11),
                      m_parent.m_jit->GetRegister(12), m_parent.m_jit->GetRegister(13),
                      m_parent.m_jit->GetRegister(14), m_parent.m_jit->GetRegister(15),
                      m_parent.m_jit->GetRegister(19), m_parent.m_jit->GetRegister(20),
                      m_parent.m_jit->GetRegister(21));
            // libnx's ThreadVars is exactly TLS + 0x1e0. The repeated
            // 0x1103e0 pointer is suspiciously that offset from 0x110200.
            // Compare the actual live JIT system register with the guest
            // pointer and page-table entry before attributing this to
            // allocator corruption or creating any virtual memory.
            const u64 tls = m_parent.m_cb->m_tpidrro_el0;
            const bool tls_address_safe = tls <= std::numeric_limits<u64>::max() - 0x1e0;
            LOG_ERROR(Core_ARM,
                      "EDEN_GUEST_LOW_WRITE_TLS tpidrro={:#016x} threadvars={:#016x} "
                      "tls_mapped={} threadvars_mapped={} x19_is_threadvars={}",
                      tls, tls_address_safe ? tls + 0x1e0 : 0,
                      m_memory.IsValidVirtualAddress(tls),
                      tls_address_safe && m_memory.IsValidVirtualAddress(tls + 0x1e0),
                      tls_address_safe && m_parent.m_jit->GetRegister(19) == tls + 0x1e0);
            const bool slot108_mapped = tls_address_safe &&
                m_memory.IsValidVirtualAddressRange(tls + 0x108, sizeof(u64));
            LOG_ERROR(Core_ARM,
                      "EDEN_NS1_TLS_FAULT_SLOT tls={:#x} slot108_mapped={} slot108={:#x} "
                      "program={:#x} app={} switch2={}",
                      tls, slot108_mapped,
                      slot108_mapped ? m_memory.Read64(tls + 0x108) : 0,
                      m_process->GetProgramId(), m_process->IsApplication(),
                      m_process->IsSwitch2());
        }
    }
#endif
    if (CheckMemoryAccess(vaddr, 8, Kernel::DebugWatchpointType::Write)) {
        m_memory.Write64(vaddr, value);
    }
}
void DynarmicCallbacks64::MemoryWrite128(u64 vaddr, Dynarmic::A64::Vector value) {
    if (CheckMemoryAccess(vaddr, 16, Kernel::DebugWatchpointType::Write)) {
        m_memory.Write64(vaddr, value[0]);
        m_memory.Write64(vaddr + 8, value[1]);
    }
}

bool DynarmicCallbacks64::MemoryWriteExclusive8(u64 vaddr, std::uint8_t value, std::uint8_t expected) {
    return CheckMemoryAccess(vaddr, 1, Kernel::DebugWatchpointType::Write) &&
            m_memory.WriteExclusive8(vaddr, value, expected);
}
bool DynarmicCallbacks64::MemoryWriteExclusive16(u64 vaddr, std::uint16_t value, std::uint16_t expected) {
    return CheckMemoryAccess(vaddr, 2, Kernel::DebugWatchpointType::Write) &&
            m_memory.WriteExclusive16(vaddr, value, expected);
}
bool DynarmicCallbacks64::MemoryWriteExclusive32(u64 vaddr, std::uint32_t value, std::uint32_t expected) {
    return CheckMemoryAccess(vaddr, 4, Kernel::DebugWatchpointType::Write) &&
            m_memory.WriteExclusive32(vaddr, value, expected);
}
bool DynarmicCallbacks64::MemoryWriteExclusive64(u64 vaddr, std::uint64_t value, std::uint64_t expected) {
    return CheckMemoryAccess(vaddr, 8, Kernel::DebugWatchpointType::Write) &&
            m_memory.WriteExclusive64(vaddr, value, expected);
}
bool DynarmicCallbacks64::MemoryWriteExclusive128(u64 vaddr, Dynarmic::A64::Vector value, Dynarmic::A64::Vector expected) {
    return CheckMemoryAccess(vaddr, 16, Kernel::DebugWatchpointType::Write) &&
            m_memory.WriteExclusive128(vaddr, value, expected);
}

void DynarmicCallbacks64::InstructionCacheOperationRaised(Dynarmic::A64::InstructionCacheOperation op, u64 value) {
    last_code_addr = u64(-1); //invalidate cached page
    switch (op) {
    case Dynarmic::A64::InstructionCacheOperation::InvalidateByVAToPoU: {
        static constexpr u64 ICACHE_LINE_SIZE = 64;
        const u64 cache_line_start = value & ~(ICACHE_LINE_SIZE - 1);
        Core::InvalidateInstructionCacheRange(m_process, cache_line_start, ICACHE_LINE_SIZE);
        break;
    }
    case Dynarmic::A64::InstructionCacheOperation::InvalidateAllToPoU:
    case Dynarmic::A64::InstructionCacheOperation::InvalidateAllToPoUInnerSharable:
        m_parent.ClearInstructionCache();
        break;
    default:
        LOG_DEBUG(Core_ARM, "Unprocesseed instruction cache operation: {}", op);
        break;
    }
    m_parent.m_jit->HaltExecution(Dynarmic::HaltReason::CacheInvalidation);
}

void DynarmicCallbacks64::ExceptionRaised(u64 pc, Dynarmic::A64::Exception exception) {
    switch (exception) {
    case Dynarmic::A64::Exception::WaitForInterrupt:
    case Dynarmic::A64::Exception::WaitForEvent:
    case Dynarmic::A64::Exception::SendEvent:
    case Dynarmic::A64::Exception::SendEventLocal:
    case Dynarmic::A64::Exception::Yield:
        LOG_TRACE(Core_ARM, "ExceptionRaised(exception = {}, pc = {:08X}, code = {:08X}, cached = {:08X})", std::size_t(exception), pc, m_memory.Read32(pc), MemoryReadCode(pc).value_or(0));
        return;
    case Dynarmic::A64::Exception::NoExecuteFault:
        LOG_CRITICAL(Core_ARM, "Cannot execute instruction at unmapped address {:#016x}", pc);
        ReturnException(pc, PrefetchAbort);
        return;
    default:
        if (m_debugger_enabled) {
            ReturnException(pc, InstructionBreakpoint);
        } else {
            m_parent.LogBacktrace(m_process);
            LOG_CRITICAL(Core_ARM, "ExceptionRaised(exception = {}, pc = {:08X}, code = {:08X})", static_cast<std::size_t>(exception), pc, m_memory.Read32(pc));
        }
    }
}

void DynarmicCallbacks64::CallSVC(u32 svc) {
    m_parent.m_svc = svc;
    m_parent.m_jit->HaltExecution(SupervisorCall);
}

void DynarmicCallbacks64::AddTicks(u64 ticks) {
    ASSERT(!m_parent.m_uses_wall_clock && "Dynarmic ticking disabled");
    // Divide the number of ticks by the amount of CPU cores. TODO(Subv): This yields only a
    // rough approximation of the amount of executed ticks in the system, it may be thrown off
    // if not all cores are doing a similar amount of work. Instead of doing this, we should
    // device a way so that timing is consistent across all cores without increasing the ticks 4
    // times.
    u64 amortized_ticks = ticks / Core::Hardware::NUM_CPU_CORES;
    // Always execute at least one tick.
    amortized_ticks = std::max<u64>(amortized_ticks, 1);
    m_parent.m_system.CoreTiming().AddTicks(amortized_ticks);
}

u64 DynarmicCallbacks64::GetTicksRemaining() {
    ASSERT(!m_parent.m_uses_wall_clock && "Dynarmic ticking disabled");
    return std::max<s64>(m_parent.m_system.CoreTiming().downcount, 0);
}

u64 DynarmicCallbacks64::GetCNTPCT() {
    return m_parent.m_system.CoreTiming().GetClockTicks();
}

bool DynarmicCallbacks64::CheckMemoryAccess(u64 addr, u64 size, Kernel::DebugWatchpointType type) {
    if (!m_check_memory_access) {
        return true;
    }

    if (!m_memory.IsValidVirtualAddressRange(addr, size)) {
        LOG_CRITICAL(Core_ARM, "Stopping execution due to unmapped memory access at {:#x}",
                        addr);
        m_parent.m_jit->HaltExecution(PrefetchAbort);
        return false;
    }

    if (!m_debugger_enabled) {
        return true;
    }

    const auto match{m_parent.MatchingWatchpoint(addr, size, type)};
    if (match) {
        m_parent.m_halted_watchpoint = match;
        m_parent.m_jit->HaltExecution(DataAbort);
        return false;
    }

    return true;
}

void DynarmicCallbacks64::ReturnException(u64 pc, Dynarmic::HaltReason hr) {
    m_parent.GetContext(m_parent.m_breakpoint_context);
    m_parent.m_breakpoint_context.pc = pc;
    m_parent.m_jit->HaltExecution(hr);
}

void ArmDynarmic64::MakeJit(Common::PageTable* page_table, std::size_t address_space_bits) {
    Dynarmic::A64::UserConfig config;

    // Callbacks
    config.callbacks = std::addressof(*m_cb);

    // Memory
    if (page_table) {
        // Dynarmic will not write to the page table, const_cast is safe here
        config.page_table = reinterpret_cast<void**>(
            const_cast<Common::PageTable::PageEntryData*>(page_table->entries.data()));
        config.page_table_address_space_bits = std::uint32_t(address_space_bits);
        config.page_table_pointer_mask = Common::PageTable::ATTRIBUTE_MASK;
        config.page_table_marked_bit = 0;
        config.silently_mirror_page_table = false;
        config.absolute_offset_page_table = true;
        config.detect_misaligned_access_via_page_table = 16 | 32 | 64 | 128;
        config.only_detect_misalignment_via_page_table_on_page_boundary = true;

        config.fastmem_pointer = page_table->fastmem_arena ?
            std::optional<uintptr_t>{reinterpret_cast<uintptr_t>(page_table->fastmem_arena)} :
            std::nullopt;
        config.fastmem_address_space_bits = std::uint32_t(address_space_bits);
        config.silently_mirror_fastmem = false;

        #if defined(EDEN_INLINE_EXCLUSIVES) && EDEN_INLINE_EXCLUSIVES
        config.fastmem_exclusive_access = true;
        #else
        config.fastmem_exclusive_access = config.fastmem_pointer != std::nullopt;
        #endif
        config.recompile_on_exclusive_fastmem_failure = true;

        if (reinterpret_cast<u64>(m_system.DeviceMemory().buffer.BackingBasePointer() +
            Kernel::Board::Nintendo::Nx::KSystemControl::Init::GetIntendedMemorySize()) < (1ULL << 39)) {
            // Systems like FreeBSD allocate memory really low by default, and since we pack our page table entries,
            // we have to manually sign extend when our actual pointer is negative.
            config.page_table_sign_extension = std::countl_zero(Common::PageTable::ATTRIBUTE_MASK);
        }
    }

    // Multi-process state
    config.processor_id = std::uint8_t(m_core_index);
    config.global_monitor = &m_exclusive_monitor.monitor;

    // System registers
    config.tpidrro_el0 = &m_cb->m_tpidrro_el0;
    config.tpidr_el0 = &m_cb->m_tpidr_el0;
    config.dczid_el0 = 4;
    config.ctr_el0 = 0x8444c004;
#ifdef EDEN_NS2_GUEST_COUNTER
    config.cntfrq_el0 = static_cast<u32>(Eden::GuestCounter::Rate());
#else
    config.cntfrq_el0 = Hardware::CNTFREQ;
#endif

    // Unpredictable instructions
    config.define_unpredictable_behaviour = true;

    // Timing
    config.wall_clock_cntpct = m_uses_wall_clock;
    config.enable_cycle_counting = !m_uses_wall_clock;

    // Code cache size
#if defined(ARCHITECTURE_arm64) || defined(__sun__) || defined(__NetBSD__) || defined(__DragonFly__) || defined(__OpenBSD__)
    config.code_cache_size = std::uint32_t(128_MiB);
#else
    config.code_cache_size = std::uint32_t(16_MiB);
#endif

    // Allow memory fault handling to work
    if (m_system.DebuggerEnabled()) {
        config.check_halt_on_memory_access = true;
    }

    // null_jit
    if (!page_table) {
        // Don't waste too much memory on null_jit
        config.code_cache_size = std::uint32_t(8_MiB);
    }

    switch (Settings::values.cpu_accuracy.GetValue()) {
    // Debug mode
    case Settings::CpuAccuracy::Debugging:
        if (!Settings::values.cpuopt_page_tables) {
            config.page_table = nullptr;
        }
        if (!Settings::values.cpuopt_block_linking) {
            config.optimizations &= ~Dynarmic::OptimizationFlag::BlockLinking;
        }
        if (!Settings::values.cpuopt_return_stack_buffer) {
            config.optimizations &= ~Dynarmic::OptimizationFlag::ReturnStackBuffer;
        }
        if (!Settings::values.cpuopt_fast_dispatcher) {
            config.optimizations &= ~Dynarmic::OptimizationFlag::FastDispatch;
        }
        if (!Settings::values.cpuopt_context_elimination) {
            config.optimizations &= ~Dynarmic::OptimizationFlag::GetSetElimination;
        }
        if (!Settings::values.cpuopt_const_prop) {
            config.optimizations &= ~Dynarmic::OptimizationFlag::ConstProp;
        }
        if (!Settings::values.cpuopt_misc_ir) {
            config.optimizations &= ~Dynarmic::OptimizationFlag::MiscIROpt;
        }
        if (!Settings::values.cpuopt_reduce_misalign_checks) {
            config.only_detect_misalignment_via_page_table_on_page_boundary = false;
        }
        if (!Settings::values.cpuopt_fastmem) {
            config.fastmem_pointer = std::nullopt;
            config.fastmem_exclusive_access = false;
        }
        if (!Settings::values.cpuopt_fastmem_exclusives) {
            config.fastmem_exclusive_access = false;
        }
        if (!Settings::values.cpuopt_recompile_exclusives) {
            config.recompile_on_exclusive_fastmem_failure = false;
        }
        if (!Settings::values.cpuopt_ignore_memory_aborts) {
            config.check_halt_on_memory_access = true;
        }
        break;
    // Unsafe optimizations
    case Settings::CpuAccuracy::Unsafe:
        config.unsafe_optimizations = true;
        if (!Settings::values.cpuopt_unsafe_host_mmu) {
            config.fastmem_pointer = std::nullopt;
            config.fastmem_exclusive_access = false;
        }
        if (Settings::values.cpuopt_unsafe_unfuse_fma) {
            config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_UnfuseFMA;
        }
        if (Settings::values.cpuopt_unsafe_reduce_fp_error) {
            config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_ReducedErrorFP;
        }
        if (Settings::values.cpuopt_unsafe_inaccurate_nan) {
            config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_InaccurateNaN;
        }
        if (Settings::values.cpuopt_unsafe_fastmem_check) {
            config.fastmem_address_space_bits = 64;
        }
        if (Settings::values.cpuopt_unsafe_ignore_global_monitor) {
            config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_IgnoreGlobalMonitor;
        }
        break;
    // Safe optimisations
    case Settings::CpuAccuracy::Auto:
        config.unsafe_optimizations = true;
        config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_UnfuseFMA;
        config.fastmem_address_space_bits = 64;
        config.optimizations |= Dynarmic::OptimizationFlag::Unsafe_IgnoreGlobalMonitor;
        break;
    // Paranoia mode for debugging optimizations
    case Settings::CpuAccuracy::Paranoid:
        config.unsafe_optimizations = false;
        config.optimizations = Dynarmic::no_optimizations;
        break;
    case Settings::CpuAccuracy::Accurate:
    default:
        break;
    }
    if (!Settings::IsFastmemEnabled()) {
        config.fastmem_pointer = std::nullopt;
        config.fastmem_exclusive_access = false;
    }
    m_jit.emplace(config);
}

HaltReason ArmDynarmic64::RunThread(Kernel::KThread* thread) {
    m_jit->ClearExclusiveState();
    return TranslateHaltReason(m_jit->Run());
}

HaltReason ArmDynarmic64::StepThread(Kernel::KThread* thread) {
    m_jit->ClearExclusiveState();
    return TranslateHaltReason(m_jit->Step());
}

u32 ArmDynarmic64::GetSvcNumber() const {
    return m_svc;
}

void ArmDynarmic64::GetSvcArguments(std::span<uint64_t, 8> args) const {
    Dynarmic::A64::Jit const& j = *m_jit;
    for (size_t i = 0; i < 8; i++)
        args[i] = j.GetRegister(i);
}

void ArmDynarmic64::SetSvcArguments(std::span<const uint64_t, 8> args) {
    Dynarmic::A64::Jit& j = *m_jit;
    for (size_t i = 0; i < 8; i++)
        j.SetRegister(i, args[i]);
}

const Kernel::DebugWatchpoint* ArmDynarmic64::HaltedWatchpoint() const {
    return m_halted_watchpoint;
}

void ArmDynarmic64::RewindBreakpointInstruction() {
    this->SetContext(m_breakpoint_context);
}

ArmDynarmic64::ArmDynarmic64(System& system, bool uses_wall_clock, Kernel::KProcess* process, DynarmicExclusiveMonitor& exclusive_monitor, std::size_t core_index)
    : ArmInterface{uses_wall_clock}, m_system{system}, m_exclusive_monitor{exclusive_monitor}
    , m_cb(std::make_optional<DynarmicCallbacks64>(*this, process))
    , m_core_index{core_index}
{
    auto& page_table = process->GetPageTable().GetBasePageTable();
    auto& page_table_impl = page_table.GetImpl();
    MakeJit(&page_table_impl, page_table.GetAddressSpaceWidth());
}

ArmDynarmic64::~ArmDynarmic64() = default;

void ArmDynarmic64::SetTpidrroEl0(u64 value) {
    m_cb->m_tpidrro_el0 = value;
}

void ArmDynarmic64::GetContext(Kernel::Svc::ThreadContext& ctx) const {
    Dynarmic::A64::Jit const& j = *m_jit;
    auto gpr = j.GetRegisters();
    auto fpr = j.GetVectors();
    // TODO: this is inconvenient
    for (size_t i = 0; i < 29; i++)
        ctx.r[i] = gpr[i];
    ctx.fp = gpr[29];
    ctx.lr = gpr[30];
    ctx.sp = j.GetSP();
    ctx.pc = j.GetPC();
    ctx.pstate = j.GetPstate();
    ctx.v = fpr;
    ctx.fpcr = j.GetFpcr();
    ctx.fpsr = j.GetFpsr();
    ctx.tpidr = m_cb->m_tpidr_el0;
}

void ArmDynarmic64::SetContext(const Kernel::Svc::ThreadContext& ctx) {
    Dynarmic::A64::Jit& j = *m_jit;
    // TODO: this is inconvenient
    std::array<u64, 31> gpr;
    for (size_t i = 0; i < 29; i++)
        gpr[i] = ctx.r[i];
    gpr[29] = ctx.fp;
    gpr[30] = ctx.lr;
    j.SetRegisters(gpr);
    j.SetSP(ctx.sp);
    j.SetPC(ctx.pc);
    j.SetPstate(ctx.pstate);
    j.SetVectors(ctx.v);
    j.SetFpcr(ctx.fpcr);
    j.SetFpsr(ctx.fpsr);
    m_cb->m_tpidr_el0 = ctx.tpidr;
}

void ArmDynarmic64::SignalInterrupt(Kernel::KThread* thread) {
    m_jit->HaltExecution(BreakLoop);
}

void ArmDynarmic64::ClearInstructionCache() {
    m_cb->last_code_addr = u64(-1);
    m_jit->ClearCache();
}

void ArmDynarmic64::InvalidateCacheRange(u64 addr, std::size_t size) {
    if (size == 0) {
        return;
    }
    m_cb->last_code_addr = u64(-1);
    m_jit->InvalidateCacheRange(addr, size);
}

} // namespace Core
