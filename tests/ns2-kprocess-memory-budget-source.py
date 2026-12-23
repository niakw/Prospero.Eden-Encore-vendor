#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Pin the narrow upstream NS2 KProcess memory-budget backport.

This is source qualification only. In the selected canonical owner, the
KProcess::Run successor must differ from pinned Eden only by bounded PS5
stack/context receipts, and KProcess::LoadFromMetadata must differ only by
Eglantine/Lichii dce3adbc's IsSwitch2 process-memory budget. Other reviewed
canonical KProcess changes are qualified by their own gates. The unmerged
Lichii #1773 128 GiB alias generation propagation is deliberately absent;
VAMM parity is qualified by ns2_alias_64g_upstream_parity_host.py.
"""
from pathlib import Path
import hashlib

ROOT = Path(__file__).resolve().parents[1]
BASE = ROOT / "sources/eden/src/core/hle/kernel/k_process.cpp"
ACTIVE = ROOT / "encore-active/eden/src/core/hle/kernel/k_process.cpp"

base = BASE.read_text()
active = ACTIVE.read_text()

# PS5 receipt compile successor: KProcessAddress is Common::ProcessAddress, a
# TypedAddress with no integer conversion operator. Qualify Eden's supported
# accessor, then normalize only the five log operands in the audit copy so the
# historical dce3adbc / #1773 receipts remain byte-for-byte immutable.
typed = (ROOT / "sources/eden/src/common/typed_address.h").read_text()
assert "constexpr inline uint64_t GetInteger(Common::TypedAddress<Virtual, T> address)" in typed
assert "return address.GetValue();" in typed
typed_receipts = (
    ("static_cast<unsigned long long>(GetInteger(stack_bottom))",
     "static_cast<unsigned long long>(stack_bottom)", 1),
    ("static_cast<unsigned long long>(GetInteger(stack_top))",
     "static_cast<unsigned long long>(stack_top)", 2),
    ("static_cast<unsigned long long>(GetInteger(probe))",
     "static_cast<unsigned long long>(probe)", 1),
    ("static_cast<unsigned long long>(GetInteger(this->GetEntryPoint()))",
     "static_cast<unsigned long long>(this->GetEntryPoint())", 1),
)
for current, historical, expected_count in typed_receipts:
    assert active.count(current) == expected_count, (current, active.count(current))
    assert historical not in active
    active = active.replace(current, historical)
print("NS2_KPROCESS_TYPED_ADDRESS_RECEIPT_PASS", "operands=5", "api=GetInteger")

# Keep Lichii #1773's unmerged generation-dependent page-table ABI absent.
# A process-local generation bit is now intentionally retained: it is populated
# from the effective NPDM and consumed by HLE/SM without changing page-table geometry.
assert "const bool is_switch2 = metadata.IsSwitch2();" in active
assert "m_is_switch2 = is_switch2;" in active
assert "aslr_space_start, metadata.IsSwitch2())" not in active
assert "aslr_space_start, is_switch2" not in active
assert active.count("metadata.IsSwitch2()") == 1

def blob(text: str) -> str:
    raw = text.encode()
    return hashlib.sha1(b"blob " + str(len(raw)).encode() + bytes([0]) + raw).hexdigest()

block = """    // Upstream Eglantine/Lichii dce3adbc: Switch 2 applications size
    // nninitStartup heap from total memory, which exceeds the ordinary
    // 64-bit heap region. Count the alias region too, bounded by the
    // process resource limit. The generation bit occupies the existing
    // KProcess bitfield byte and is inert for Switch 1 metadata.
    if (m_is_switch2) {
        m_max_process_memory =
            m_page_table.GetHeapRegionSize() + m_page_table.GetAliasRegionSize();
    }

"""

assert active.count(block) == 1
assert base.count(block) == 0
assert active.count("metadata.IsSwitch2()") == 1
assert "m_is_switch2 = is_switch2;" in active

stack_receipt = """#if defined(PS5_NATIVE)
        // Fatal guest PC=4 reports on PS5 showed SP in a state=0 region.
        // Prove the page-table state immediately after the real KProcess map,
        // before any thread runs or teardown can modify it. One receipt per
        // process start; no guest memory is dereferenced.
        KMemoryInfo stack_info{};
        Svc::PageInfo stack_page{};
        const KProcessAddress probe = stack_top - 16;
        const bool stack_query =
            !m_page_table.QueryInfo(&stack_info, &stack_page, probe).IsError();
        std::fprintf(stderr,
                     "EDEN_MAIN_STACK_MAP bottom=0x%llx top=0x%llx bytes=0x%llx "
                     "probe=0x%llx query=%s start=0x%llx size=0x%llx state=%u\\n",
                     static_cast<unsigned long long>(stack_bottom),
                     static_cast<unsigned long long>(stack_top),
                     static_cast<unsigned long long>(stack_size),
                     static_cast<unsigned long long>(probe),
                     stack_query ? "ok" : "failed",
                     static_cast<unsigned long long>(stack_info.m_address),
                     static_cast<unsigned long long>(stack_info.m_size),
                     static_cast<unsigned>(stack_info.m_state));
#endif
"""
context_receipt = """#if defined(PS5_NATIVE)
    {
        const auto& initial_context = main_thread->GetContext();
        std::fprintf(stderr,
                     "EDEN_MAIN_THREAD_CONTEXT entry=0x%llx pc=0x%llx sp=0x%llx "
                     "lr=0x%llx stack_top=0x%llx\\n",
                     static_cast<unsigned long long>(this->GetEntryPoint()),
                     static_cast<unsigned long long>(initial_context.pc),
                     static_cast<unsigned long long>(initial_context.sp),
                     static_cast<unsigned long long>(initial_context.lr),
                     static_cast<unsigned long long>(stack_top));
    }
#endif
"""

assert active.count(stack_receipt) == 1
assert active.count(context_receipt) == 1
run = active.split("Result KProcess::Run(", 1)[1].split("\nResult KProcess::Terminate(", 1)[0]
assert run.index("m_page_table.MapPages(") < run.index("EDEN_MAIN_STACK_MAP")
assert run.index("EDEN_MAIN_STACK_MAP") < run.index("KThread::InitializeUserThread(")
assert run.index("KThread::InitializeUserThread(") < run.index("EDEN_MAIN_THREAD_CONTEXT")
assert "m_page_table.QueryInfo(&stack_info, &stack_page, probe)" in run
assert "stack_top - 16" in run
assert "initial_context.sp" in run and "initial_context.pc" in run

restored = active.replace(stack_receipt, "", 1).replace(context_receipt, "", 1)
restored = restored.replace(
    "    // Preserve the generation decoded from the effective NPDM on the process itself.\n"
    "    // This is the same process-level source of truth used by Lichii/Eglantine and\n"
    "    // avoids inferring Switch 2 from a title-id prefix in HLE services.\n"
    "    const bool is_switch2 = metadata.IsSwitch2();\n\n", "", 1)
restored = restored.replace("    m_is_switch2 = is_switch2;\n", "", 1)
restored = restored.replace(block, "", 1)

# The shared canonical KProcess::Run also has an independently reviewed
# libnx TLS+0x110 ABI repair. Require that exact runtime successor and
# normalize only this known source divergence; preserve the full Run replay
# for every unrelated statement, and do not revert the runtime fix.
homebrew_tls_policy = """    // Legacy libnx homebrew stores its TLS pointer array beginning at
    // TLS+0x108. Slot 1 is TLS+0x110; publishing the main-thread kernel
    // handle there makes old NROs dereference that handle (0x1103e0 in the
    // three SwitchGDX witnesses) as an application pointer and crash.
    // The NRO homebrew ABI already publishes the real handle in its
    // MainThreadHandle ConfigEntry. Preserve the newer Horizon TLS field
    // for titled applications and NS2/libounce, never for untitled NS1 NROs.
    if (this->IsSwitch2() || !this->IsApplication() || this->GetProgramId() != 0) {
        this->GetMemory().Write32(GetInteger(main_thread->GetTlsAddress()) + 0x110, thread_handle);
    }

"""
legacy_tls_slot = """    // Pass the thread handle to the thread local region.
    this->GetMemory().Write32(GetInteger(main_thread->GetTlsAddress()) + 0x110, thread_handle);

"""
assert active.count(homebrew_tls_policy) == 1
assert base.count(legacy_tls_slot) == 1
assert restored.count(homebrew_tls_policy) == 1
restored = restored.replace(homebrew_tls_policy, legacy_tls_slot, 1)

# This test was originally written against the dedicated ns2-runtime owner.
# After canonicalization, k_process.cpp legitimately carries other reviewed
# changes (for example teardown timing). Keep exact replay confined to the two
# methods this gate owns instead of falsely requiring whole-file identity.
def method_body(text: str, start: str, end: str) -> str:
    assert text.count(start) == 1, start
    return text.split(start, 1)[1].split(end, 1)[0]

assert method_body(restored, "Result KProcess::Run(", "\nResult KProcess::Terminate(") == \
       method_body(base, "Result KProcess::Run(", "\nResult KProcess::Terminate(")
assert method_body(restored, "Result KProcess::LoadFromMetadata(", "\nvoid KProcess::LoadModule(") == \
       method_body(base, "Result KProcess::LoadFromMetadata(", "\nvoid KProcess::LoadModule(")

assert blob(base) == "f338b293eb5feadceed8948b89ba0b77dcd17c26"

method = active.split("Result KProcess::LoadFromMetadata(", 1)[1].split(
    "\nvoid KProcess::LoadModule(", 1
)[0]
assert method.index("metadata.IsSwitch2()") < method.index("this->Initialize(")
assert method.index("m_is_switch2 = is_switch2;") < method.index("InitializeInterfaces(kernel)")
assert method.count("GetHeapRegionSize() + m_page_table.GetAliasRegionSize()") == 1

print("NS2_KPROCESS_MEMORY_BUDGET_SOURCE_PASS upstream=dce3adbc alias64_parity=1 no_1773_page_table_abi=1 process_generation=1 stack_receipt=1 thread_context_receipt=1")
