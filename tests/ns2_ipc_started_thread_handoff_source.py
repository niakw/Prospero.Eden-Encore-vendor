#!/usr/bin/env python3
from pathlib import Path
R=Path(__file__).resolve().parents[1]
hdr=(R/"encore-active/eden/src/core/hle/kernel/k_thread.h").read_text()
thr=(R/"encore-active/eden/src/core/hle/kernel/k_thread.cpp").read_text()
start=(R/"encore-active/eden/src/core/hle/kernel/svc/svc_thread.cpp").read_text()
ipc=(R/"encore-active/eden/src/core/hle/kernel/svc/svc_ipc_standard.cpp").read_text()
assert "std::vector<KThread*>& GetPendingStartedThreads()" in hdr
assert "std::vector<KThread*> m_pending_started_threads;" in hdr
assert "for (KThread* thread : m_pending_started_threads)" in thr
assert "m_pending_started_threads.clear();" in thr
for x in (
 "thread->GetActiveCore() == cur_thread.GetActiveCore()",
 "thread->GetPriority() > cur_thread.GetPriority()",
 "thread->Open(system.Kernel());",
 "cur_thread.GetPendingStartedThreads().push_back(thread.GetPointerUnsafe());",
): assert x in start,x
for x in (
 "#include <chrono>",
 '#include "core/hle/kernel/k_scheduler.h"',
 "std::chrono::milliseconds(20)",
 "KScopedSchedulerLock sl{kernel};",
 "thread->GetState() == ThreadState::Runnable",
 "thread->GetWaitingLockInfo() != nullptr",
 "kernel.HardwareTimer().GetTick() + 50'000",
 "thread->Close(kernel);",
 "pending.clear();",
): assert x in ipc,x
assert ipc.index("session->SendSyncRequest") < ipc.index("GetPendingStartedThreads")
assert ipc.index("GetPendingStartedThreads") < ipc.index("R_RETURN(result)")
print("NS2_IPC_STARTED_THREAD_HANDOFF_SOURCE_PASS upstream=3140648 bound_ms=20 scheduler_lock=1")


# Preserve the thread-start handoff from Lichii/Eglantine, but use Encore's
# canonical virtual-to-physical mapping rather than folding virtual IDs in SVCs.
assert "bool HasEnteredKernel() const" in hdr
assert "void SetEnteredKernel()" in hdr
assert "std::atomic<bool> m_entered_kernel{false};" in hdr
for x in (
    "core_id == 6 || core_id == 7 || core_id == 63",
    "!thread->HasEnteredKernel()",
    "std::chrono::milliseconds(5)",
    "std::this_thread::yield();",
): assert x in start,x
active_svc=(R/"encore-active/eden/src/core/hle/kernel/svc.cpp").read_text()
assert active_svc.index("SaveSvcArguments(process, args)") < active_svc.index("GetCurrentThread(kernel).SetEnteredKernel()")
# The two SVCs must preserve NPDM permission checks and pass original virtual
# values through to the existing KThread translation (6/7/63 -> system core).
assert "FoldExtraCoreId" not in start and "FoldExtraCoreMask" not in start
create=start[start.index("Result CreateThread("):start.index("Result StartThread(")]
affinity=start[start.index("Result SetThreadCoreMask("):start.index("Result GetThreadId(")]
assert create.index("IsValidVirtualCoreId(core_id)") < create.index("process.GetCoreMask()") < create.index("KThread::InitializeUserThread")
assert "priority, core_id, std::addressof(process)" in create
assert affinity.index("(affinity_mask | process_core_mask) == process_core_mask") < affinity.index("((1ULL << core_id) & affinity_mask)") < affinity.index("thread->SetCoreMask(system.Kernel(), core_id, affinity_mask)")
assert "m_virtual_ideal_core_id = virt_core;" in thr
assert "m_virtual_affinity_mask = v_affinity_mask;" in thr
assert "Core::Hardware::VirtualToPhysicalCoreMap[virt_core]" in thr
assert "Core::Hardware::VirtualToPhysicalCoreMap[next]" in thr
# Legacy startup cadence: keep Run and reference retention for both generations,
# but restrict the additional first-SVC wait to the effective NS2 process.
start_thread=start[start.index("Result StartThread("):start.index("void ExitThread(")]
assert start_thread.index("thread->Run(") < start_thread.index("GetPendingStartedThreads()") < start_thread.index("if (!GetCurrentProcess(kernel).IsSwitch2())") < start_thread.index("!thread->HasEnteredKernel()")
assert "if (!GetCurrentProcess(kernel).IsSwitch2()) {\n        R_SUCCEED();\n    }" in start_thread
assert "GetProgramId()" not in start_thread
print("NS2_THREAD_FIRST_SVC_HANDOFF_SOURCE_PASS upstream=current-lichii-eglantine canonical_virtual_affinity=1 bound_ms=5")
