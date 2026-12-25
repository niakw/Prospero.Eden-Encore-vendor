#!/usr/bin/env python3
from pathlib import Path
R=Path(__file__).resolve().parents[1]

# NS2 shutdown regression (Pokopia/DK, 26/11): the main process can enter
# gpu_core->NotifyShutdown while a native GPFIFO is parked or draining an
# inter-list dependency. The GPU pthread join must not depend on an unbounded
# ReleaseFences(true), and cancellation must not publish unexecuted work.
dma=(R/"encore-active/eden/src/video_core/dma_pusher.cpp").read_text()
dma_header=(R/"encore-active/eden/src/video_core/dma_pusher.h").read_text()
puller=(R/"encore-active/eden/src/video_core/engines/puller.cpp").read_text()
native_mme_state=(R/"encore-active/eden/src/video_core/native_ampere_macro_state.h").read_text()
native_nvhost=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_gpu.cpp").read_text()
native_process_registry=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/native_gpu_process_registry.h").read_text()
native_scheduler=(R/"encore-active/eden/src/video_core/control/scheduler.h").read_text()
gpu_header=(R/"encore-active/eden/src/video_core/gpu.h").read_text()
gpu_vulkan=(R/"encore-active/eden/src/video_core/gpu_vulkan.cpp").read_text()
dispatch=dma.split("void DmaPusher::DispatchCalls() {",1)[1].split(
    "\n[[noreturn]] void DmaPusher::FailNativeSubmission",1)[0]
step=dma.split("bool DmaPusher::Step() {",1)[1].split(
    "\nvoid DmaPusher::ProcessCommands",1)[0]
process=dma.split("void DmaPusher::ProcessCommands",1)[1].split(
    "\n// NVN2 may split",1)[0]
resume=puller.split("bool Puller::ResumeNativeAcquire(DmaPusher& dma_pusher) {",1)[1].split(
    "\n// One release contract",1)[0]
native_acquire=puller.split("void Puller::ProcessNativeSemaphoreExecute",1)[1].split(
    "\nvoid Puller::ProcessSemaphoreAcquire",1)[0]
# C797/C7C0 expose 256 CALL_MME method pairs over 0xe00..0xfff, backed
# by 128 position entries. The high half must alias the low table instead of
# quarantining an otherwise valid native channel.
assert "macro_method>=0x1000" in native_mme_state
assert "std::size_t{(macro_method-0xe00u)>>1}%bank->positions.size()" in native_mme_state
# The high 128 macro-method aliases still use the same 0x80-entry table,
# but that table and its 0x8000 words belong to a process-generation bank.
# Every GPU channel keeps an independent TU104 interpreter and DRAM.
# The reset position table defaults to PC 0, as in Lichii's real 3D
# owner, only when all three words at PC 0 have been uploaded. A sparse
# high-bank upload must not accidentally execute unwritten zero code.
for token in (
    "static constexpr std::size_t MaxPositions=0x80;",
    "static constexpr std::size_t MaxCodeWords=0x8000;",
    "std::array<Word,MaxPositions> positions{};",
    "std::array<bool,MaxPositions> bound{};",
    "std::shared_ptr<CodeBank> bank;",
    "std::scoped_lock lock{bank->mutex};",
    "std::uint8_t initial_instruction_writes{};",
    "if (bank->write_offset < 3)",
    "1u << bank->write_offset",
    "if (!bank->bound[index] && bank->initial_instruction_writes != 0x7u)",
    "bank->positions[index]",
    "std::span<const Word>{bank->code.data(),bank->uploaded}",
    "TuringMacroInterpreter interpreter;",
    "DataRam owned_dram{};",
    "DataRam* active_dram{};",
    "struct NativeAmpereMacroBanks {",
):
    assert token in native_mme_state,token
# Lichii's NativeMacroContext owns one MacroEngine (and native_write_offset)
# per process bank. Maxwell's visible upload pointer is still per channel,
# but that register must not turn the *native code stream* cursor into
# independent per-channel state. The PS5 owner now shares code and cursor.
code_bank=native_mme_state.split("struct CodeBank {",1)[1].split("\n    };",1)[0]
assert "std::size_t write_offset{};" in code_bank
assert "position_pointer" not in code_bank
native_state_owner=native_mme_state.split("class NativeAmpereMacroState final {",1)[1]
private_state=native_state_owner.split("\nprivate:",1)[1]
assert "Word position_pointer{};" in private_state
assert "    std::size_t write_offset{};" not in private_state
for token in (
    "bank->write_offset = start_word < bank->code.size()",
    "if (bank->write_offset >= bank->code.size()) return true;",
    "bank->code[bank->write_offset++]=word;",
    "bank->uploaded=std::max(bank->uploaded,bank->write_offset);",
    "position_pointer=index;",
    "if (position_pointer < bank->positions.size()) {",
    "bank->positions[position_pointer]=start_pc;",
    "bank->bound[position_pointer]=true;",
    "++position_pointer;",
    "else if (advance_out_of_range) {",
):
    assert token in native_mme_state,token
# Exactly the upstream word-level boundary: preserve final partial
# instruction words without wrapping large guest instruction pointers.
assert "const std::uint64_t start_word = std::uint64_t{instruction_index} * 3;" in native_mme_state
assert "static_cast<std::size_t>(start_word)" in native_mme_state
assert ": bank->code.size();" in native_mme_state
# TU104 C797 increments the guest-visible upload cursor even when the
# position slot is not present; C7C0 preserves its private cursor outside
# the table. Both accept invalid (unused) PC values at upload and reject
# them only when the program actually executes.
assert "bool BindPosition(Word start_pc, bool advance_out_of_range=true)" in native_mme_state
assert "if (position_pointer>=bank->positions.size() ||" not in native_mme_state
assert "start_pc>=MaxCodeWords/3) return false;" not in native_mme_state
assert "if (!bank->BindPosition(value, false))" in puller
assert "if (!native_3d->BindPosition(value))" in puller
assert "if(std::size_t{start}*3+2>=bank->uploaded)" in native_mme_state
native_channel_registry=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/native_gpu_channel_registry.h").read_text()
for token in (
    "AcquireNativeMacroBanks(",
    "std::map<const Kernel::KProcess*, MacroOwner> macro_banks;",
    "void RetireProcessGeneration(const Kernel::KProcess* process, std::uint64_t generation)",
    "NativeGpuProcessRegistry::Instance().IsCurrent({process, generation})",
    "macro_banks.erase(macros);",
):
    assert token in native_channel_registry,token
# Erasing the process bank simply because the last channel detached loses
# the TU104 upload across legitimate same-process channel rebinds. Require
# final-session retirement, not the historical early channel-unbind cleanup.
assert "macro_banks.erase(process);" not in native_channel_registry
assert "RetireProcessGeneration(ticket->process, ticket->generation)" in (
    R/"encore-active/eden/src/core/hle/service/am/service/gpu_worker_shared.cpp"
).read_text()
bank_owner=puller.split("NativeGpuChannelRegistry::AcquireNativeMacroBanks(",1)[1].split(
    "} // namespace Service::Nvidia::Devices",1)[0]
assert "ticket.process, ticket.generation" in bank_owner
assert "existing->second.generation == ticket.generation" in bank_owner
assert "macro_banks[ticket.process] = {ticket.generation, banks};" in bank_owner
assert "catch (const std::bad_alloc&)" in bank_owner
assert puller.count("AcquireNativeMacroBanks(&dma_pusher.channel_state)") == 1
assert puller.count("AcquireNativeMacroBanks(&pusher.channel_state)") == 2
assert "macro_method>=0xf00" not in native_mme_state
assert puller.count("method>=0x1000 || values.empty()") == 1
assert puller.count("method >= 0x1000 || values.empty()") == 1
assert "method>=0xf00 || values.empty()" not in puller
assert "method >= 0xf00 || values.empty()" not in puller
assert "if (!system.IsPoweredOn() || system.IsShuttingDown())" in dispatch
assert dispatch.index("if (!system.IsPoweredOn() || system.IsShuttingDown())") < dispatch.index(
    "system.GPU().FlushCommands();")
assert "if (system.IsShuttingDown() || !system.IsPoweredOn())" in step
assert "if (system.IsShuttingDown() || !system.IsPoweredOn())" in process
interlist=step.split("if (signal_sync) {",1)[1]
assert "std::shared_ptr<NativeInterlistFenceState> native_interlist_fence;" in dma_header
assert "std::make_shared<NativeInterlistFenceState>()" in interlist
assert "native_interlist_fence = state;" in interlist
assert "SignalNativeFence([state]()" in interlist
assert "SignalNativeFence([this]()" not in interlist
assert "state->complete.store(true, std::memory_order_release);" in interlist
assert "std::atomic<bool> complete{false};" in dma_header
assert "return native_interlist_fence || puller.HasPendingNativeAcquire()" in dma_header
interlist_resume = dma.split("bool DmaPusher::ResumeNativeInterlistFence() {", 1)[1].split(
    "bool DmaPusher::ResumeNativeAcquire()", 1)[0]
assert "native_interlist_fence->complete.load(std::memory_order_acquire)" in interlist_resume
assert interlist_resume.index("return false;") < interlist_resume.index("native_interlist_fence.reset();")
assert "if (!ResumeNativeInterlistFence()) return false;" in dma
assert "wait_for" not in interlist_resume and "state->cv" not in dma
assert "if (signal_sync && native_interlist_fence)" not in step
assert "rasterizer->ReleaseFences(true);" not in interlist
assert "if (dma_pusher.system.IsShuttingDown() || !dma_pusher.system.IsPoweredOn())" in resume
assert "rasterizer->ReleaseFences(" not in resume
# The Ampere acquire section starts after operation validation; legacy Maxwell
# ReleaseFences calls elsewhere in puller.cpp are intentionally untouched.
ampere_wait=native_acquire.split("if (operation > 5U)",1)[1]
assert "rasterizer->ReleaseFences(" not in ampere_wait
assert "ReadCoherentNativeSemaphore(dma_pusher, address)" in ampere_wait

# Extract and compile the actual native snapshot-epoch method. A completed
# GPU semaphore cannot prove that a command list copied at SubmitGPFIFO is
# immutable: MKW and Pokopia can populate an unread suffix before release.
# Both producer types must force the exact same coherent unread-tail path.
import shutil
import subprocess
import tempfile

note_sig="    void NoteNativeAcquireResolved(bool gpu_produced) noexcept {"
assert dma_header.count(note_sig)==1
note_start=dma_header.index(note_sig)
note_end=dma_header.index("\n    }",note_start)+len("\n    }")
actual_note=dma_header[note_start:note_end]
assert "native_snapshot_epoch.fetch_add(1, std::memory_order_release)" in actual_note
assert "native_snapshot_refresh_pending = true;" in actual_note
assert "native_snapshot_resume_safe = false;" in actual_note
assert "if (native_using_snapshot)" in actual_note
assert "if (gpu_produced)" not in actual_note, "GPU-complete is not snapshot immutable"
assert "NoteNativeAcquireResolved(true);" in puller
assert "NoteNativeAcquireResolved(observed.gpu_produced);" in puller
# Preserve the existing full owner chain: epoch invalidates snapshots,
# refresh skips consumed words, and SafeRead fetches the suffix.
refresh=dma.split("void DmaPusher::RefreshQueuedNativeSnapshots() {",1)[1]
for proof in (
    "list.submitted_valid[i] = 0;",
    "if (i < first_entry) continue;",
    "list.snapshot_epoch = epoch;",
):
    assert proof in refresh, proof
for proof in (
    "command_list.snapshot_epoch ==",
    "native_snapshot_epoch.load(std::memory_order_acquire)",
    "command_resume_offset = offset_before + index;",
    "headers.data(), headers.size()}.subspan(command_resume_offset)",
):
    assert proof in dma, proof

snapshot_fixture=r"""
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
using u64=std::uint64_t;
struct DmaPusher {
    std::atomic<u64> native_snapshot_epoch{0};
    bool native_snapshot_refresh_pending{};
    bool native_snapshot_resume_safe{};
    bool native_using_snapshot{};
    bool native_snapshot_restart{};
    u64 NativeSnapshotEpoch() const noexcept {
        return native_snapshot_epoch.load(std::memory_order_acquire);
    }
__ACTUAL_NATIVE_ACQUIRE_NOTE__
};
int main() {
    // A snapshot of commands [semaphore, old_command] was taken at submit.
    // The guest writes new_command before releasing either semaphore kind.
    for (bool gpu_produced : {false,true}) {
        DmaPusher p;
        p.native_snapshot_epoch.store(7, std::memory_order_release);
        p.native_snapshot_resume_safe=true;
        p.native_using_snapshot=true;
        const u64 copied_epoch=p.NativeSnapshotEpoch();
        const unsigned old_command=0x111, new_command=0x222;
        p.NoteNativeAcquireResolved(gpu_produced);
        assert(p.NativeSnapshotEpoch()==copied_epoch+1);
        assert(p.native_snapshot_refresh_pending);
        assert(!p.native_snapshot_resume_safe);
        assert(p.native_snapshot_restart);
        // The real Step epoch check rejects the old copied command;
        // refresh must copy only the unread suffix, not the semaphore.
        const bool old_copy_eligible=copied_epoch==p.NativeSnapshotEpoch();
        assert(!old_copy_eligible);
        unsigned consumed_prefix=1;
        unsigned executed_tail=old_copy_eligible ? old_command : new_command;
        assert(consumed_prefix==1 && executed_tail==new_command);
        // A parked (not currently scanning) channel still invalidates its
        // future command lists, but need not restart a nonexistent reader.
        p.native_snapshot_refresh_pending=false;
        p.native_snapshot_restart=false;
        p.native_using_snapshot=false;
        const u64 later=p.NativeSnapshotEpoch();
        p.NoteNativeAcquireResolved(gpu_produced);
        assert(p.NativeSnapshotEpoch()==later+1);
        assert(p.native_snapshot_refresh_pending);
        assert(!p.native_snapshot_restart);
    }
    std::puts("NS2_NATIVE_GPFIFO_GPU_CPU_SEMAPHORE_SNAPSHOT_PASS");
}
""".replace("__ACTUAL_NATIVE_ACQUIRE_NOTE__",actual_note)
assert "std::atomic<u64>" in snapshot_fixture and snapshot_fixture.count(actual_note)==1
legacy_gpu_note=actual_note.replace(
    "        (void)gpu_produced;\n",
    "        if (gpu_produced) {\n"
    "            native_snapshot_resume_safe = true;\n"
    "            return;\n"
    "        }\n",1)
assert legacy_gpu_note!=actual_note
legacy_fixture=snapshot_fixture.replace(actual_note,legacy_gpu_note)
compilers=[cc for cc in ("clang++","g++") if shutil.which(cc)]
assert len(compilers)==2,compilers
with tempfile.TemporaryDirectory(prefix="encore-native-snapshot-") as directory:
    for cc in compilers:
        for label,source,expect_pass in (
            ("current",snapshot_fixture,True),
            ("old_gpu_reuse",legacy_fixture,False),
        ):
            unit=Path(directory)/(cc.replace("+","p")+label+".cpp")
            unit.write_text(source)
            executable=unit.with_suffix("")
            build=subprocess.run(
                [cc,"-std=c++20","-O2","-Wall","-Wextra","-Werror",
                 "-UNDEBUG","-fsanitize=undefined","-fno-sanitize-recover=all",
                 str(unit),"-o",str(executable)],
                capture_output=True,text=True,timeout=60)
            assert build.returncode==0,(cc,label,build.stderr[-2500:])
            run=subprocess.run([str(executable)],capture_output=True,
                               text=True,timeout=20)
            assert (run.returncode==0)==expect_pass,(
                cc,label,run.returncode,run.stderr[-1200:])
            if expect_pass:
                assert "NS2_NATIVE_GPFIFO_GPU_CPU_SEMAPHORE_SNAPSHOT_PASS" in run.stdout
            print("NS2_NATIVE_GPFIFO_SNAPSHOT",cc,label,"PASS")

# Generic NS2 frame ownership: CPU-authored populated GPFIFO words are copied
# at SubmitGPFIFO without any per-title runtime exception. A completely zero
# native snapshot has no meaningful command stream to preserve and therefore
# remains on the execution-time coherent fetch path, matching hardware fetch
# semantics and the upstream Bananza producer-race fix.
assert "0x040074a01bf12000" not in native_nvhost
# SubmitGPFIFO, but any resolved native semaphore release invalidates unread
# copies, including GPU-produced releases. Producer provenance still informs
# VI2's wait policy; it must not authorize stale command snapshots.
for token in (
    "std::vector<CommandHeader> submitted_words;",
    "std::vector<std::size_t> submitted_offsets;",
    "std::vector<u8> submitted_valid;",
    "u64 snapshot_epoch{};",
    "NativeSnapshotEpoch() const noexcept",
    "NoteNativeAcquireResolved(bool gpu_produced)",
):
    assert token in dma_header, token
for token in (
    "entries.submitted_words.resize(total_words)",
    "entries.snapshot_epoch =",
    "dma_pusher.NativeSnapshotEpoch()",
    "memory_manager->IsMemoryDirty(",
    "memory_manager->ReadBlockUnsafe(",
    "const bool empty = std::all_of(",
    "return word.argument == 0;",
    "entries.submitted_valid[i] = !empty;",
):
    assert token in native_nvhost, token
for token in (
    "bool use_snapshot = false;",
    "command_list.snapshot_epoch ==",
    "native_snapshot_epoch.load(std::memory_order_acquire)",
    "native_snapshot_resume_safe",
    "native_snapshot_restart",
    "submitted.subspan(command_resume_offset)",
):
    assert token in step, token
for token in (
    "RecordGpuSemaphoreValue(",
    "BeginGpuSemaphoreRelease(",
    "EndGpuSemaphoreRelease(",
    "HasPendingGpuSemaphoreRelease(",
    "IsGpuProducedSemaphoreValue(",
    "MaxSemaphoreWaiters = 64",
    "RegisterSemaphoreWaiter(",
    "ConsumeSemaphoreWaiterLatch(",
    "RemoveSemaphoreWaiter(",
    "semaphore_waiters",
    "SemaphoreWaiterMatches(",
):
    assert token in native_process_registry, token
record_gpu=native_process_registry.split("void RecordGpuSemaphoreValue(",1)[1].split(
    "\n    // Register a backend GPU producer",1)[0]
assert record_gpu.index("SemaphoreWaiterMatches(*waiter, value)") < record_gpu.index(
    "for (std::size_t i = 0; i < entry.gpu_semaphore_value_count; ++i)")
assert "page == start || page == start + 0x1000" in native_process_registry
assert puller.count("BeginGpuSemaphoreRelease(") >= 4
assert puller.count("EndGpuSemaphoreRelease(") == 8
lease_owner = puller.split("struct NativeSemaphoreReleaseLease {", 1)[1].split(
    "// 0xC797 Ampere host SEM_EXECUTE", 1)[0]
assert "owned.exchange(false, std::memory_order_acq_rel)" in lease_owner
assert "~NativeSemaphoreReleaseLease() { Cancel(); }" in lease_owner
assert lease_owner.count("lease->Cancel();") == 2
assert "if (lease->Claim())" in lease_owner
assert "if (!transferred)" in lease_owner
assert "transferred = true;" in lease_owner
for token in (
    "PendingNativeAcquireHasGpuProducer(",
    "HasPendingGpuSemaphoreRelease(",
    "NoteNativeAcquireResolved(observed.gpu_produced)",
    "RegisterSemaphoreWaiter(",
    "ConsumeSemaphoreWaiterLatch(",
    "RemoveSemaphoreWaiter(",
):
    assert token in puller, token
ampere_wait=native_acquire.split("if (operation > 5U)",1)[1]
assert ampere_wait.index("RegisterSemaphoreWaiter(") < ampere_wait.index(
    "ReadCoherentNativeSemaphore(dma_pusher, address)")
assert resume.index("ConsumeSemaphoreWaiterLatch(") < resume.index(
    "ReadCoherentNativeSemaphore(dma_pusher, pending.address)")
resume_after_read=resume.split("const auto observed = ReadCoherentNativeSemaphore",1)[1]
assert resume_after_read.index("RemoveSemaphoreWaiter(") < resume_after_read.index(
    "pending_native_acquire.reset()")
channel_registry=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/native_gpu_channel_registry.h").read_text()
unbind=channel_registry.split("void Unbind(const Tegra::Control::ChannelState* channel) {",1)[1].split(
    "\n    }\nprivate:",1)[0]
assert unbind.index("RemoveSemaphoreWaiter(") < unbind.index("channels.erase(channel)")
assert "HasCpuBlockedNativeChannels() const" in native_scheduler
# The VI2 observer must sample the pusher under its execution lease, not
# only the list mutex. Contention must not block the presenting CPU.
scheduler_query = (R/"encore-active/eden/src/video_core/control/scheduler.cpp").read_text().split(
    "bool Scheduler::HasCpuBlockedNativeChannels() const {", 1)[1].split("\n}\n", 1)[0]
assert "mutable std::mutex gpu_submit_guard;" in native_scheduler
assert scheduler_query.index("gpu_submit_guard, std::try_to_lock") < scheduler_query.index(
    "pending_guard, std::try_to_lock") < scheduler_query.index("HasCpuBlockedNativeAcquire()")
assert "if (!gpu_lock.owns_lock())" in scheduler_query
assert "if (!lock.owns_lock())" in scheduler_query
assert scheduler_query.count("return false;") == 2
assert "HasCpuBlockedNativeChannels() const;" in gpu_header
assert "impl->scheduler.HasCpuBlockedNativeChannels()" in gpu_vulkan

shared=(R/"encore-active/eden/src/core/hle/service/am/service/gpu_worker_shared.h").read_text()
worker=(R/"encore-active/eden/src/core/hle/service/am/service/gpu_worker.cpp").read_text()
worker_hdr=(R/"encore-active/eden/src/core/hle/service/am/service/gpu_worker.h").read_text()
# Source owner: 211/216 and native NVDRV maps must take a coherent
# allocated/retired/range snapshot under the NvMap handle mutex. Any later
# pin revalidates it, and the GMMU/AS owner never holds that handle mutex.
native_handle=(R/"encore-active/eden/src/core/hle/service/nvdrv/core/nvmap.h").read_text()
native_as=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.cpp").read_text()
snapshot=native_handle.split("SnapshotNativeRange(",1)[1].split("\n        }",1)[0]
assert snapshot.index("std::scoped_lock lock{mutex}") < snapshot.index("!allocated") < snapshot.index("native_retired")
assert "offset > orig_size || length > orig_size - offset" in snapshot
assert "NativeRangeSnapshot{session_id, orig_size, kind, size}" in snapshot
assert worker.count("SnapshotNativeRange(") == 2
assert native_as.count("SnapshotNativeRange(") >= 5
# NS2 GSV 423 references an NVMap parent which can be freed concurrently by
# the guest. The address, native generation and original allocation extent
# must be sampled under the same mutex used by NvMap Free/Alloc.
gsv_parent = (R/"encore-active/eden/src/core/hle/service/am/service/graphics_supervisor.cpp").read_text().split(
    "void IGraphicsSupervisor::BindNativeGpuMemory(HLERequestContext& ctx) {", 1)[1].split(
    "std::shared_ptr<Nvidia::Devices::nvhost_as_gpu>", 1)[0]
for token in (
    "const std::scoped_lock parent_lock{parent->mutex};",
    "!parent->native_retired",
    "parent->dupes > 0 || parent->internal_dupes > 0",
    "offset <= parent->orig_size",
    "request->size <= parent->orig_size - offset",
    "parent_session_id = parent->session_id",
):
    assert token in gsv_parent, token
assert (gsv_parent.index("const std::scoped_lock parent_lock{parent->mutex};") <
        gsv_parent.index("parent->allocated") <
        gsv_parent.index("parent_session_id = parent->session_id") <
        gsv_parent.index("container.GetSession(parent_session_id)") <
        gsv_parent.index("m_native_parents.try_emplace(") <
        gsv_parent.index("parent->Duplicate(true)") <
        gsv_parent.index("nvmap.PinHandle(request->parent, false)"))
assert "parent->size" not in gsv_parent
nvmap_owner = (R/"encore-active/eden/src/core/hle/service/nvdrv/core/nvmap.cpp").read_text()
duplicate = nvmap_owner.split("NvResult NvMap::Handle::Duplicate(bool internal_session) {", 1)[1].split(
    "\nNvMap::NvMap(", 1)[0]
assert duplicate.index("std::scoped_lock lock(mutex);") < duplicate.index(
    "(dupes <= 0 && internal_dupes <= 0 && pins <= 0)") < duplicate.index(
    "internal_dupes++")

# GSV 428 must describe real 429 native-window image IDs as well as
# decoder/chat image pools; Lichii and Eglantine both expose this metadata.
# A query is not a GPU map, so no synthetic mapping, pin or frame may appear.
native_layout=(R/"encore-active/eden/src/core/hle/service/am/service/native_image_layout.h").read_text()
query_helper=native_layout.split("DescribeNativeImageForQuery(",1)[1].split(
    "class NativeImageLedger",1)[0]
for token in (
    "CalculateNativeImageRequirements(image.preference, 1)",
    "image.size > std::numeric_limits<u32>::max()",
    "reply.backing_offset = image.offset;",
    "reply.fields[0] = 1ULL | (u64{image.preference[1]} << 32);",
    "reply.fields[2] = u64{image.preference[4]} |",
    "reply.fields[5] = image.size << 32;",
):
    assert token in query_helper,token
native_428=(R/"encore-active/eden/src/core/hle/service/am/service/graphics_supervisor.cpp").read_text().split(
    "void IGraphicsSupervisor::QueryVideoGpuImage(HLERequestContext& ctx) {",1)[1].split(
    "void IGraphicsSupervisor::MapVideoGpuImage(HLERequestContext& ctx) {",1)[0]
assert native_428.index("m_video_pools.Lookup(packet[2])") < native_428.index(
    "m_native_images.Get(packet[2])")
assert native_428.index("DescribeNativeImageForQuery(*image)") < native_428.index(
    "handle->SnapshotNativeRange(image->offset, image->size)") < native_428.index(
    "session->process == m_process") < native_428.index(
    "descriptor = native->fields;")
assert "MapNativeImage(" not in native_428
assert "ResultSuccess;" in native_428
# Upstream MKW 1.8.0 boot row 126: NVN needs BOTH 428 metadata and
# 426's real GMMU mapping. A valid 429 image must not be a video-pool miss.
native_426=(R/"encore-active/eden/src/core/hle/service/am/service/graphics_supervisor.cpp").read_text().split(
    "void IGraphicsSupervisor::MapVideoGpuImage(HLERequestContext& ctx) {",1)[1].split(
    "void IGraphicsSupervisor::UnmapVideoGpuImage(HLERequestContext& ctx) {",1)[0]
assert native_426.index("m_video_pools.Lookup(packet[2])") < native_426.index(
    "m_native_images.Get(packet[2])")
native_426_path=native_426.split("m_native_images.Get(packet[2])",1)[1]
for token in (
    "DescribeNativeImageForQuery(*native_image)",
    "m_native_memory.Get(native_image->backing)",
    "handle->SnapshotNativeRange(native_image->offset,",
    "session->process == m_process",
    "m_video_mappings.try_emplace(",
    "as->MapNativeImage(",
    "m_video_mappings.erase(staged)",
    "second_reply = native->backing_offset;",
):
    assert token in native_426_path,token
assert native_426_path.index("m_video_mappings.try_emplace(") < native_426_path.index(
    "as->MapNativeImage(")
native_430=(R/"encore-active/eden/src/core/hle/service/am/service/graphics_supervisor.cpp").read_text().split(
    "void IGraphicsSupervisor::DestroyNativeImage(HLERequestContext& ctx) {",1)[1].split(
    "void IGraphicsSupervisor::CalculateFeatureImagePoolRequirements(",1)[0]
assert native_430.index("m_video_mappings.begin()") < native_430.index(
    "result = mapped ? Kernel::ResultBusy") < native_430.index(
    "FreeHandle(") < native_430.index("m_native_images.Destroy(packet[2])")

present_owner = (R/"encore-active/eden/src/core/hle/service/am/service/graphics_supervisor.cpp").read_text()
present = present_owner.split("IGraphicsSupervisor::GetPresentImage(u32 id) {",1)[1].split(
    "void IGraphicsSupervisor::InitializeDisplayContext(",1)[0]
for owner, lock_name in (("handle", "handle_lock"),
                         ("parent", "parent_lock"),
                         ("backing_handle", "backing_lock")):
    assert f"std::scoped_lock {lock_name}{{{owner}->mutex}}" in present
assert present.index("handle_lock{handle->mutex}") < present.index("image->offset > handle->orig_size")
assert present.index("parent_lock{parent->mutex}") < present.index("child_address-parent_address")
assert present.index("backing_lock{backing_handle->mutex}") < present.index("backing_handle->Duplicate(true)")
assert present.count("native_retired") == 3
assert "parent_session->process != m_process" in present
assert present.index("backing_session->process != m_process") < present.index("backing_handle->Duplicate(true)")
worker_map=worker.split("void IGpuWorker::NormalMapGpuMemory4K(",1)[1].split("void IGpuWorker::NormalModifyGpuMemory4K",1)[0]
assert "backing->allocated" not in worker_map
assert "backing->orig_size" not in worker_map
native_map=native_as.split("NvResult nvhost_as_gpu::MapNative4K(",1)[1].split("NvResult nvhost_as_gpu::MapNativeImage(",1)[0]
assert "handle->allocated" not in native_map and "handle->orig_size" not in native_map
assert native_map.index("SnapshotNativeRange(") < native_map.index("const std::scoped_lock lock{mutex}")

registration=(R/"encore-active/eden/src/core/hle/service/am/service/gpu_memory_registration.h").read_text()
# libounce gsvGpuMap reads the selected kind after worker 211 succeeds.
# Both 211 and 212 signal completion on the actual slot and return the
# selected guest kind only after the mapping transaction has succeeded.
map211=worker.split("void IGpuWorker::NormalMapGpuMemory4K(HLERequestContext& ctx) {",1)[1].split(
    "void IGpuWorker::NormalModifyGpuMemory4K(HLERequestContext& ctx) {",1)[0]
mod212=worker.split("void IGpuWorker::NormalModifyGpuMemory4K(HLERequestContext& ctx) {",1)[1].split(
    "void IGpuWorker::NormalUnmapGpuMemory4K(HLERequestContext& ctx) {",1)[0]
assert "m_shared->events[request->notification]->Signal(kernel);" in map211
assert "IPC::ResponseBuilder rb{ctx, 3};" in map211
assert "u32 selected{};" in map211
assert "if (result.IsSuccess())\n            selected = request->selected_kind;" in map211
assert map211.index("ledger.CommitPrepared(staged_ledger)") < map211.index("selected = request->selected_kind;")
assert map211.index("rb.Push(result.raw);") < map211.index("rb.Push(selected);")
assert "IPC::ResponseBuilder rb{ctx, 3};" in mod212
assert "rb.Push(selected);" in mod212
# A 215/216 GMMU page-table OOM can poison an ALREADY-BACKED 214 AS.
# The worker destructor must detect it before any NVMap release and must
# skip both resident CPU alias retirement and NvCore CloseSession.
teardown=worker.split("IGpuWorker::~IGpuWorker() {",1)[1].split(
    "Result IGpuWorker::BackGpuOnlyRegion(",1)[0]
for token in (
    "for (const auto id : m_shared->address_spaces.OwnedIds())",
    "as->IsNativeSparsePoisoned()",
    "if (!m_quarantined_nv_session)\n    for (const auto& [key, mapping]",
    "if (!m_quarantined_nv_session) {\n"
    "        const std::scoped_lock lock{m_shared->mutex};\n"
    "        for (const u32 memory_id : m_memory)",
    "if (!m_quarantined_nv_session)\n    while (!m_dense_regions.empty())",
    "if (!m_quarantined_nv_session)\n    for (const u32 id : m_memory)",
    "for (auto& [key, region] : m_dense_regions)",
    "(void)region.pages.release();",
    "if (m_nv_session && !m_quarantined_nv_session)",
):
    assert token in teardown,token
assert teardown.index("as->IsNativeSparsePoisoned()") < teardown.index(
    "for (const auto& [key, mapping]")
assert teardown.index("for (auto& [key, region] : m_dense_regions)") < teardown.index(
    "if (m_nv_session && !m_quarantined_nv_session)")

native_as_h=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.h").read_text()
native_as_cpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.cpp").read_text()
# A partially OOM-committed GMMU must never lose its physical page backing.
# Native NvMap FreeHandle(final dupe) can unmap pins; the selected GPU-only
# backing owner must quarantine the CPU alias + KPageGroup in this rare case.
assert "[[nodiscard]] bool IsNativeSparsePoisoned();" in native_as_h
poison=native_as_cpp.split("bool nvhost_as_gpu::IsNativeSparsePoisoned() {",1)[1].split("\n}",1)[0]
assert "std::scoped_lock lock{mutex};" in poison
assert "return native_sparse_poisoned;" in poison
dense=worker.split("Result IGpuWorker::BackGpuOnlyRegion(",1)[1].split(
    "bool IGpuWorker::RetireGpuOnlyRegion(",1)[0]
assert "mapping_as->RemapNativeSparse(" in dense
worker_cpp_destructor=worker.split("IGpuWorker::~IGpuWorker() {",1)[1].split(
    "Result IGpuWorker::BackGpuOnlyRegion(",1)[0]
assert "bool m_quarantined_nv_session{};" in worker_hdr
assert "if (m_nv_session && !m_quarantined_nv_session)" in worker_cpp_destructor
assert "if (m_nv_session && m_quarantined_nv_session)" in worker_cpp_destructor
assert "mapping_as->IsNativeSparsePoisoned()" in dense
quarantine=dense.split("if (mapping_as && mapping_as->IsNativeSparsePoisoned()) {",1)[1].split(
    "if (handle) {",1)[0]
for token in ("m_quarantined_nv_session = true;",
              "(void)pages.release();", "return Kernel::ResultOutOfResource;"):
    assert token in quarantine,token
assert dense.index("mapping_as->IsNativeSparsePoisoned()") < dense.index(
    "nvmap.FreeHandle(id, false)")

worker_protocol=(R/"encore-active/eden/src/core/hle/service/am/service/gpu_worker_protocol.h").read_text()
# MKW recreates sparse region 214 at the exact same start VA while
# growing its extent. Encore must retire that exact predecessor like a 215
# before reserving the replacement, but keep arbitrary overlap fail-closed.
for token in (
    "std::optional<Mapping> ExactSparse(",
    "PrepareSparseReplacingExact(",
    "if (exact == mappings.end() || !exact->second.sparse)",
    "next->second.address - address < size",
    "previous->second.address < previous->second.address + previous->second.size"
):
    # The last predicate is checked structurally below because the production
    # expression is written as an overflow-free subtraction.
    if token.startswith("previous->second.address <"):
        continue
    assert token in worker_protocol, token
create_sparse=worker.split(
    "void IGpuWorker::CreateSparseRegion(HLERequestContext& ctx) {",1
)[1].split("\nvoid IGpuWorker::DestroySparseRegion(",1)[0]
# TIPC 214 word 7 is not a byte-sized page-shift field. MKW emits
# 0x60c/0xa0c: low byte 0x0c selects 4-KiB pages while bit 0x200 marks
# a sparse reservation. Keep word-8 mode support for previously qualified
# callers, but flagged regions must never enter dense GPU-only backing.
for token in (
    "inline constexpr u32 GpuSparseRegionFlag = 0x200U;",
    "u32 page_flags;",
    "static_cast<u8>(packet[7] & 0xffU)",
    "(request.page_flags & GpuSparseRegionFlag) != 0",
    "request.allocation_mode == 1",
):
    assert token in registration, token
assert "if (!IsSparseGpuRegion(*request)) {" in create_sparse
assert "if (request->allocation_mode == 0) {" not in create_sparse

for token in (
    "m_mappings.ExactSparse(request->address_space, request->begin)",
    "m_mappings.PrepareSparseReplacingExact(",
    '"214_replace_wait_idle"',
    "system.GPU().WaitForIdle();",
    "as->ReleaseNativeSparse4K(",
    "RetireGpuOnlyRegion(",
    "m_mappings.RecordReleasedSparse(",
    "as->ReserveNativeSparse4K(",
):
    assert token in create_sparse, token
assert create_sparse.index("m_mappings.PrepareSparseReplacingExact(") < create_sparse.index(
    "system.GPU().WaitForIdle();") < create_sparse.index(
    "as->ReleaseNativeSparse4K(") < create_sparse.index(
    "m_mappings.RecordReleasedSparse(") < create_sparse.index(
    "as->ReserveNativeSparse4K(")

# Worker 172/173 are real SDK debug-label metadata on *live* NVMap
# handles. The selected worker must neither echo Success for retired IDs nor
# allocate a fake label object without recording its data.
for command, name in ((172, "SetGpuMemoryUserDebugLabel"),
                      (173, "SetGpuMemorySdkDebugLabel")):
    assert f'{{{command}, &IGpuWorker::{name}, "{name}"}}' in worker
    assert f"void {name}(HLERequestContext& ctx);" in worker_hdr
    sig = f"void IGpuWorker::{name}(HLERequestContext& ctx) {{"
    assert worker.count(sig) == 1
    body = worker.split(sig, 1)[1].split("\n}\n", 1)[0]
    for needle in ("std::find(m_memory.begin(), m_memory.end(), request->id)",
                   "m_pending_device_unlocks.contains(request->id)",
                   "GetNvMapFile().GetHandle(request->id)",
                   "m_memory_debug_labels.try_emplace(request->id)",
                   "catch (const std::bad_alloc&)",
                   "result = ResultSuccess"):
        assert needle in body, (name, needle)
for needle in ("packet.size() != 7", "packet[0] != 0xbc", "packet[1] != 5",
               "packet.size() != 5", "packet[0] != 0xbd", "packet[1] != 3",
               "DecodeGpuMemoryUserDebugLabel", "DecodeGpuMemorySdkDebugLabel"):
    assert needle in registration, needle
assert "std::map<u32, MemoryDebugLabels> m_memory_debug_labels;" in worker_hdr
release = worker.split("Result IGpuWorker::ReleaseMemory", 1)[1].split(
    "void IGpuWorker::CreateGpuAccessibleMemory", 1)[0]
assert release.count("m_memory_debug_labels.erase(id);") == 2

# Worker service IDs 209/210 correspond to SDK TIPC request words 0xE1/0xE2
# (the TIPC service command envelope accounts for +0x10). Metadata remains
# keyed to a live process-owned GPU address space and creates no GPU mapping.
for command, name in ((209, "SetGpuSegmentUserDebugLabel"),
                      (210, "SetGpuSegmentSdkDebugLabel")):
    assert f'{{{command}, &IGpuWorker::{name}, "{name}"}}' in worker
    assert f"void {name}(HLERequestContext& ctx);" in worker_hdr
    body=worker.split(f"void IGpuWorker::{name}(HLERequestContext& ctx) {{",1)[1].split(
        "\n}\n",1)[0]
    for needle in ("std::scoped_lock lock{m_mutex, m_shared->mutex}",
                   "m_shared->FindOwnedAddressSpace(request->address_space)",
                   "m_segment_debug_labels.try_emplace(key)",
                   "m_segment_debug_labels.size() < GpuWorkerProtocol::MaxMappings",
                   "catch (const std::bad_alloc&)",
                   "result = ResultSuccess"):
        assert needle in body, (name, needle)
for needle in ("DecodeGpuSegmentUserDebugLabel", "packet.size() != 11",
               "packet[0] != 0xe1", "packet[1] != 9",
               "DecodeGpuSegmentSdkDebugLabel", "packet.size() != 9",
               "packet[0] != 0xe2", "packet[1] != 7",
               "IsValidGpuSegmentDebugRange"):
    assert needle in registration, needle
assert "std::map<std::tuple<u32, u64, u64>, SegmentDebugLabels> m_segment_debug_labels;" in worker_hdr

# Worker 171 is a real nn::gpu SDK command, not a global success stub.
assert '{171, &IGpuWorker::EnsureGpuMemoryComptags, "EnsureGpuMemoryComptags"}' in worker
assert "void EnsureGpuMemoryComptags(HLERequestContext& ctx);" in worker_hdr
for needle in ("packet.size() != 3", "packet[0] != 0xbb", "packet[1] != 1",
               "packet[2] == 0"):
    assert needle in registration, needle
ensure=worker.split("void IGpuWorker::EnsureGpuMemoryComptags(HLERequestContext& ctx) {",1)[1].split(
    "\n}\n",1)[0]
for needle in ("std::find(m_memory.begin(), m_memory.end(), *id)",
               "m_pending_device_unlocks.contains(*id)",
               "GetNvMapFile().GetHandle(*id)",
               "result = handle ? ResultSuccess : Kernel::ResultInvalidState"):
    assert needle in ensure, needle
assert "WaitForIdle" not in ensure
assert "CreateHandle" not in ensure and "Alloc(" not in ensure
session=(R/"encore-active/eden/src/core/hle/service/am/service/gpu_session.cpp").read_text()
proto=(R/"encore-active/eden/src/core/hle/service/am/service/gpu_session_protocol.h").read_text()
shared_cpp=(R/"encore-active/eden/src/core/hle/service/am/service/gpu_worker_shared.cpp").read_text()
registry=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/native_gpu_process_registry.h").read_text()
as_h=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.h").read_text()
as_cpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.cpp").read_text()
for x in ("struct IdentityGpuMapping","identity_gpu_mappings","AddSpace","RemoveSpace"):
    assert x in shared,x
assert "Status Remove(U32 id)" in proto

reg=worker[worker.index("Result IGpuWorker::RegisterMemory"):worker.index("Result IGpuWorker::ReleaseMemory")]
for x in ("IdentityGpuMapping{id, begin, size","as->MapNative4K(id, begin, 0, size, 0)",
          "identity.AddSpace(*owned)","identity_gpu_mappings.pop_back()"):
    assert x in reg,x
reg_replay=reg[reg.index("for (const auto owned : m_shared->address_spaces.OwnedIds())"):
               reg.index("if (identity_result.IsError())")]
assert "catch (const std::bad_alloc&)" in reg_replay
assert "if (!identity.AddSpace(*owned))" in reg_replay
assert reg_replay.index("as->UnmapNative4K(begin, size)") < reg_replay.index(
    "identity_result = Kernel::ResultInvalidState;",reg_replay.index("if (!identity.AddSpace(*owned))"))

# Worker 101 rollback must not unlock/free the guest backing after any failed
# identity retirement, nor publish a failed registration for later AS replay.
assert "R_UNLESS(!m_quarantined_nv_session, Kernel::ResultInvalidState);" in reg
assert "if (as->IsNativeSparsePoisoned()) rollback_safe = false;" in reg_replay
assert "rollback_safe = false;" in reg_replay.split("catch (const std::bad_alloc&)", 1)[1]
reg_rollback = reg.split("if (identity_result.IsError())", 1)[1]
assert "if (as->UnmapNative4K(begin, size) != Nvidia::NvResult::Success)" in reg_rollback
quarantined = reg_rollback.split("if (!rollback_safe) {", 1)[1].split("\n        }", 1)[0]
for marker in ("m_quarantined_nv_session = true;", "id = 0;",
               "return Kernel::ResultInvalidState;"):
    assert marker in quarantined, marker
assert "UnlockForDeviceAddressSpace" not in quarantined and "FreeHandle" not in quarantined
assert reg_rollback.index("identity_gpu_mappings.pop_back()") < reg_rollback.index(
    "if (!rollback_safe)") < reg_rollback.index("UnlockForDeviceAddressSpace") < reg_rollback.index("nvmap.FreeHandle")
assert reg_rollback.index("id = 0;", reg_rollback.index("nvmap.FreeHandle")) > reg_rollback.index("nvmap.FreeHandle")

release=worker[worker.index("Result IGpuWorker::ReleaseMemory"):worker.index("void IGpuWorker::CreateGpuAccessibleMemory")]
for x in ("mapping.memory == id","system.GPU().WaitForIdle()",
          "auto& ledger = owned_map.sparse_overlay ? m_sparse_overlays : m_mappings;",
          "ledger.RecordUnmapped(unmap)",
          "identity_it->RemoveSpace(as_id)","identity_gpu_mappings.erase(identity_it)",
          "handle->pins == 0"):
    assert x in release,x
assert release.index("identity_gpu_mappings.erase(identity_it)") < release.index("handle->pins == 0")

# cmd33 owns only the opaque GSV VM record.
create=session[session.index("void IGpuSession::CreateAddressSpace"):session.index("void IGpuSession::SynchronizeAddressSpace")]
for x in ("NativeGpuProcessRegistry::Instance().AllocateVm(",
          "m_shared->address_spaces.Add(*candidate)",
          "NativeGpuProcessRegistry::Instance().RemoveVm(","id = *candidate;"):
    assert x in create,x
for forbidden in ('m_module->Open("/dev/nvhost-as-gpu"', "m_module->Ioctl1(",
                  "static_cast<u32>(fd)", "MapNative4K", "AllocAsEx"):
    assert forbidden not in create,forbidden
register_vm=session.split("Result IGpuSession::RegisterAddressSpace(u32 id) {",1)[1].split("\n}",1)[0]
assert "NativeGpuProcessRegistry::Instance().RegisterVm(m_process, id)" in register_vm
for x in ("AllocateVm(","RegisterVm(","FindRegisteredVmOwner(","RemoveVm(",
          "std::array<std::optional<VmEntry>, 8> vms{};"):
    assert x in registry,x

# Worker101 replay is now part of the actual NVDRV AS_IMPORT publication.
bind=shared_cpp.split("Nvidia::NvResult GpuWorkerSharedState::BindImportedAddressSpace(",1)[1].split("\n}",1)[0]
for x in ("address_spaces.Registered(id)","opened_gpu_as.try_emplace(id, as)",
          "for (auto& identity : identity_gpu_mappings)",
          "as->MapNative4K(identity.handle, identity.address, 0, identity.size,", "identity.KindFor(id)",
          "if (!identity.AddSpace(id))","(void)as->UnmapNative4K(identity.address, identity.size)",
          "identity.RemoveSpace(id)","opened_gpu_as.erase(id)"):
    assert x in bind,x
assert bind.index("opened_gpu_as.try_emplace(id, as)") < bind.index("as->MapNative4K(identity.handle") < bind.index("identity.AddSpace(id)")
assert bind.index("const std::scoped_lock lock{mutex}") < bind.index("opened_gpu_as.try_emplace(id, as)") < bind.index("as->CommitNativeVmImport(id)")
assert bind.index("identity.AddSpace(id)") < bind.index("as->CommitNativeVmImport(id)")
rollback=bind.split("bool rollback_safe = !as->IsNativeSparsePoisoned();",1)[1]
assert rollback.index("as->UnmapNative4K(identity.address, identity.size)") < rollback.index("identity.RemoveSpace(id)") < rollback.index("opened_gpu_as.erase(id)")

for x in ("struct NativeVmImport","u32_le version{};","u32_le vm_id{};",
          'static_assert(sizeof(NativeVmImport) == 40',"u32 m_native_vm_id{};"):
    assert x in as_h,x
case9=as_cpp.split("case 0x9: {",1)[1].split("case 0xa: {",1)[0]
for x in ("command.raw == 0x40284109U","sizeof(NativeVmImport)","ImportNativeVm(parameters)"):
    assert x in case9,x
native_import=as_cpp.split("NvResult nvhost_as_gpu::ImportNativeVm(const NativeVmImport& params) {",1)[1].split("\n}",1)[0]
for x in ("u32{params.version} != 5","u32{params.vm_id} == 0",
          "u64{params.user_first} != NativeNs2GpuVaStart",
          "u64{params.user_end} != NativeNs2GpuVaSmallSplit",
          "FindRegisteredVmOwner(","layout.big_page_size = 0x20000;",
          "layout.va_range_end = params.user_end;","layout.va_range_split = params.user_end;","AllocAsEx(layout)",
          "owner->BindImportedAddressSpace("):
    assert x in native_import,x
assert native_import.index("FindRegisteredVmOwner(") < native_import.index("AllocAsEx(layout)") < native_import.index("owner->BindImportedAddressSpace(")
assert "m_native_vm_id =" not in native_import
commit_import=as_cpp.split("bool nvhost_as_gpu::CommitNativeVmImport(u32 id) {",1)[1].split("\n}",1)[0]
assert commit_import.index("const std::scoped_lock lock{mutex}") < commit_import.index("m_native_vm_id = id;")
assert "m_native_vm_retired" in commit_import and "!NativeEpochCurrent()" in commit_import

reset=as_cpp.split("bool nvhost_as_gpu::ResetFailedNativeVmImport() {",1)[1].split("\n}",1)[0]
for x in ("!mapping_map.empty()","!allocation_map.empty()","!native_sparse_regions.empty()",
          "!native_sparse_pins.empty()","native_sparse_poisoned","gmmu.reset();",
          "vm.big_page_allocator.reset();","vm.small_page_allocator.reset();",
          "vm.big_page_size = VM::DEFAULT_BIG_PAGE_SIZE;",
          "vm.big_page_size_bits = static_cast<u32>(std::countr_zero<u32>(VM::DEFAULT_BIG_PAGE_SIZE));",
          "vm.va_range_start = static_cast<u64>(VM::DEFAULT_BIG_PAGE_SIZE) << VM::VA_START_SHIFT;",
          "vm.va_range_split = VM::DEFAULT_VA_SPLIT;",
          "vm.va_range_end = VM::DEFAULT_VA_RANGE;",
          "vm.initialised = false;"):
    assert x in reset,x
assert "vm = VM{};" not in reset
assert reset.index("gmmu.reset();") < reset.index("vm.big_page_allocator.reset();") < reset.index("vm.small_page_allocator.reset();") < reset.index("vm.initialised = false;")
on_close=as_cpp.split("void nvhost_as_gpu::OnClose(DeviceFD fd) {",1)[1].split("\n}",1)[0]
assert "ReleaseNativeVmBinding();" in on_close
unbind=shared_cpp.split("void GpuWorkerSharedState::UnbindImportedAddressSpace(",1)[1].split("\n}",1)[0]
for x in ("identity.RemoveSpace(id)","opened_gpu_as.erase(it)"):
    assert x in unbind,x

assert "native_registered = Nvidia::Devices::NativeGpuProcessRegistry::Instance().Register(process);" in shared_cpp
shared_destroy=shared_cpp.split("GpuWorkerSharedState::~GpuWorkerSharedState() {",1)[1].split("\n}",1)[0]
for x in ("NativeGpuProcessRegistry::Instance().RemoveVm(","opened_gpu_as.clear();",
          "const auto ticket = processes.CaptureTicket(native_process);",
          "processes.Unregister(native_process);",
          "RetireProcessGeneration(ticket->process, ticket->generation);"):
    assert x in shared_destroy,x
for forbidden in ("module->Close(","CloseSession(","nv_session"):
    assert forbidden not in shared_destroy,forbidden
assert (shared_destroy.index("NativeGpuProcessRegistry::Instance().RemoveVm(") <
        shared_destroy.index("opened_gpu_as.clear();") <
        shared_destroy.index("const auto ticket = processes.CaptureTicket(native_process);") <
        shared_destroy.index("processes.Unregister(native_process);") <
        shared_destroy.index("RetireProcessGeneration(ticket->process, ticket->generation);"))

# Native NVDRV descriptors keep the ABI generation they were opened under.
# GSV teardown invalidates that generation and retires imported VM ownership;
# stale Ampere FDs must fail closed instead of falling through to Maxwell.
nvhost_hdr=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_gpu.h").read_text()
nvhost_cpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_gpu.cpp").read_text()
for token in ("std::atomic<u64> m_native_generation{};",
              "std::atomic_bool m_native_vm_retired{};",
              "void RetireNativeVm(u32 id);",
              "EnsureNativeEpochCurrent()",
              "NativeEpochCurrent() const"):
    assert token in as_h, token
assert "mutable std::optional<u64> m_native_generation{};" not in as_h
assert "publishes the\\n" not in as_h
as_open=as_cpp.split("void nvhost_as_gpu::OnOpen(",1)[1].split("\n}",1)[0]
for token in ("CaptureTicket(m_native_process)",
              "m_native_generation.store(ticket->generation, std::memory_order_release)"):
    assert token in as_open, token
as_ensure=as_cpp.split("bool nvhost_as_gpu::EnsureNativeEpochCurrent() {",1)[1].split("\n}",1)[0]
for token in ("m_native_generation.load(std::memory_order_acquire)",
              "CaptureTicket(m_native_process)", "compare_exchange_strong(",
              "std::memory_order_acq_rel", "IsCurrent("):
    assert token in as_ensure, token
as_epoch=as_cpp.split("bool nvhost_as_gpu::NativeEpochCurrent() const {",1)[1].split("\n}",1)[0]
for token in ("m_native_generation.load(std::memory_order_acquire)", "IsCurrent("):
    assert token in as_epoch, token
for forbidden in ("CaptureTicket(", "compare_exchange", "m_native_generation.store("):
    assert forbidden not in as_epoch, forbidden
for ioctl in ("Ioctl1", "Ioctl2", "Ioctl3"):
    body=as_cpp.split("NvResult nvhost_as_gpu::"+ioctl+"(",1)[1].split("\n}",1)[0]
    assert "m_native_vm_retired" in body
    assert "EnsureNativeEpochCurrent()" in body
    assert "m_native_generation.load(std::memory_order_acquire)" in body
retire=as_cpp.split("void nvhost_as_gpu::RetireNativeVm(u32 id) {",1)[1].split("\n}",1)[0]
for token in ("m_native_vm_id != id", "m_native_vm_id = 0",
              "m_native_vm_retired.store(true, std::memory_order_release)"):
    assert token in retire, token
assert shared_destroy.index("as->RetireNativeVm(id)") < shared_destroy.index(
    "NativeGpuProcessRegistry::Instance().RemoveVm(")
submit_allowed = as_cpp.split("bool nvhost_as_gpu::NativeSubmissionAllowed() const {",1)[1].split("\n}",1)[0]
assert "m_native_submission_lease->load(std::memory_order_acquire)" in submit_allowed
assert "!m_native_vm_retired.load(std::memory_order_acquire)" in submit_allowed
assert "!native_sparse_poisoned.load(std::memory_order_acquire)" in submit_allowed
assert "NativeEpochCurrent()" in submit_allowed
submit_impl = nvhost_cpp.split("NvResult nvhost_gpu::SubmitGPFIFOImpl(",1)[1].split("\n}",1)[0]
assert submit_impl.index("CaptureNativeSubmissionLease()") < submit_impl.index("CaptureNativeSyncpointLease(")
assert submit_impl.index("CaptureNativeSubmissionLease()") < submit_impl.index("InitChannel(")


for token in ("::Common::unordered_map<DeviceFD, u64> native_generations;",
              "::Common::unordered_map<DeviceFD, u32> pre_native_gpfifo_entries;",
              "bool AdoptPreNativeGpfifo(DeviceFD fd);",
              "bool NativeEpochCurrent(DeviceFD fd) const;"):
    assert token in nvhost_hdr, token
gpu_open=nvhost_cpp.split("void nvhost_gpu::OnOpen(",1)[1].split("\n}",1)[0]
for token in ("CaptureTicket(session->process)",
              "native_generations.emplace(fd, ticket->generation)"):
    assert token in gpu_open, token
uses_native=nvhost_cpp.split("bool nvhost_gpu::UsesNativeAbi(DeviceFD fd) {",1)[1].split("\n}",1)[0]
for token in ("std::scoped_lock identity_lock{native_identity_mutex}",
              "sessions.find(fd)", "native_generations.contains(fd)",
              "NativeGpuProcessRegistry::Instance().CaptureTicket(session->process)",
              "native_generations.emplace(fd, ticket->generation)"):
    assert token in uses_native, token
assert "mutable ::Common::unordered_map<DeviceFD, u64> native_generations;" not in nvhost_hdr
assert "mutable std::mutex native_identity_mutex;" in nvhost_hdr
native_epoch=nvhost_cpp.split("bool nvhost_gpu::NativeEpochCurrent(DeviceFD fd) const {",1)[1].split("\n}",1)[0]
assert "std::scoped_lock identity_lock{native_identity_mutex}" in native_epoch
assert uses_native.index("native_generations.contains(fd)") < uses_native.index("CaptureTicket(session->process)")
# Late promotion is one-way and still epoch-gated at all native entry points.
gpu_close=nvhost_cpp.split("void nvhost_gpu::OnClose(",1)[1].split("\n}",1)[0]
assert "native_generations.erase(fd)" in gpu_close
assert "pre_native_gpfifo_entries.erase(fd)" in gpu_close
assert gpu_close.index("sessions.erase(fd)") < gpu_close.index("if (sessions.empty())")
for token in ("native_channel_enabled = false;", "native_gpfifo_configured = false;",
              "native_runlist_id.reset();"):
    assert token in gpu_close,token
assert gpu_close.index("if (sessions.empty())") < gpu_close.index("native_channel_enabled = false;")
assert "NativeGpuProcessRegistry::Instance().Contains" not in uses_native
epoch=nvhost_cpp.split("bool nvhost_gpu::NativeEpochCurrent(DeviceFD fd) const {",1)[1].split("\n}",1)[0]
for token in ("native_generations.find(fd)", "IsCurrent("):
    assert token in epoch, token
for ioctl in ("Ioctl1", "Ioctl2", "Ioctl3"):
    body=nvhost_cpp.split("NvResult nvhost_gpu::"+ioctl+"(",1)[1].split("\n}",1)[0]
    assert "UsesNativeAbi(fd) && !NativeEpochCurrent(fd)" in body
fd_event=nvhost_cpp.split(
    "Kernel::KEvent* nvhost_gpu::QueryEvent(DeviceFD fd, u32 event_id) {",1
)[1].split("\n}",1)[0]
assert "UsesNativeAbi(fd) && !NativeEpochCurrent(fd)" in fd_event

gsv=(R/"encore-active/eden/src/core/hle/service/am/service/graphics_supervisor.cpp").read_text()
open_gpu=gsv.split("void IGraphicsSupervisor::OpenGpuSession(HLERequestContext& ctx) {",1)[1].split("\n}",1)[0]
assert "GraphicsSupervisorProtocol::DecodeGpuSessionVersion(packet)" in open_gpu
assert "std::make_shared<IGpuSession>(system, module, m_process, *gpu_session_version)" in open_gpu
assert "catch (const std::bad_alloc&)" in open_gpu
assert "result = Kernel::ResultOutOfResource;" in open_gpu

# An AS FD can close while its scheduler channel still has queued work.
# Keep a strong AS/GMMU lease in ChannelState through GPU payload teardown.
# Maxwell/NS1 and Ampere/NS2 both require the exact bound AS lease;
# it does not allocate another GPU VA, synthetic mapping or ASID.
channel_h=(R/"encore-active/eden/src/video_core/control/channel_state.h").read_text()
as_h=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.h").read_text()
as_cpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.cpp").read_text()
assert "public std::enable_shared_from_this<nvhost_as_gpu>" in as_h
assert channel_h.index("std::shared_ptr<void> address_space_owner{};") < channel_h.index(
    "std::optional<Payload> payload;")
as_bind=as_cpp.split("NvResult nvhost_as_gpu::BindChannel(IoctlBindChannel& params) {",1)[1].split(
    "\n}",1)[0]
assert as_bind.index("const std::scoped_lock lock{mutex, gpu_channel_device->channel_mutex};") < as_bind.index(
    "auto owner = weak_from_this().lock();")
assert as_bind.index("session->process != m_native_process") < as_bind.index(
    "auto owner = weak_from_this().lock();") < as_bind.index(
    "channel.address_space_owner = std::move(owner);") < as_bind.index(
    "channel.memory_manager = gmmu.get();")
assert "#include \"core/hle/service/nvdrv/devices/native_gpu_process_registry.h\"" in as_cpp
assert as_bind.index("if (!m_channel_session_retained)") < as_bind.index(
    "container.RetainSession(*m_nv_session, m_native_process)")
assert "if (!owner) {" in as_bind

# The AS owner alone cannot prevent NvCore::CloseSession from unmapping
# every NVMap handle. The actual PS5-selected Container must hold a checked
# reference to the same live session until the last bound channel retires.
nvcore_h=(R/"encore-active/eden/src/core/hle/service/nvdrv/core/container.h").read_text()
nvcore_cpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/core/container.cpp").read_text()
assert "bool RetainSession(SessionId id, const Kernel::KProcess* process);" in nvcore_h
retain=nvcore_cpp.split("bool Container::RetainSession(SessionId id, const Kernel::KProcess* process) {",1)[1].split(
    "\n}",1)[0]
for token in ("session_guard", "impl->sessions.size()", "session.is_active",
              "session.process != process", "session.ref_count <= 0",
              "std::numeric_limits<s32>::max()", "++session.ref_count;"):
    assert token in retain,token
assert "std::optional<NvCore::SessionId> m_nv_session{};" in as_h
assert "bool m_channel_session_retained{};" in as_h
assert "m_nv_session = session_id;" in as_cpp
assert "container.CloseSession(*m_nv_session);" in as_cpp
assert as_cpp.index("container.CloseSession(*m_nv_session);") > as_cpp.index(
    "native_sparse_pins.clear();")
assert as_bind.index("container.RetainSession(*m_nv_session, m_native_process)") < as_bind.index(
    "channel.address_space_owner = std::move(owner);")
# A guest can close the native channel while its scheduler still owns a
# parked semaphore. Retire on the GPU worker *after* preceding command
# batches, remove the pending epoch, release rasterizer channel caches,
# then let the channel drop its AS/session lease. Never run this from the
# global shutdown, which has already destroyed GPU before NVDRV.
scheduler_h=(R/"encore-active/eden/src/video_core/control/scheduler.h").read_text()
scheduler_cpp=(R/"encore-active/eden/src/video_core/control/scheduler.cpp").read_text()
gpu_cpp=(R/"encore-active/eden/src/video_core/gpu_vulkan.cpp").read_text()
nvhost_cpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_gpu.cpp").read_text()
nvhost_hdr=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_gpu.h").read_text()
ioctl_serialization=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/ioctl_serialization.h").read_text()
assert "void RetireChannel(const ChannelState* old_channel);" in scheduler_h
dma_pusher_h=(R/"encore-active/eden/src/video_core/dma_pusher.h").read_text()
resume=scheduler_cpp.split("void Scheduler::ResumePendingNative(GPU& gpu) {",1)[1].split(
    "\n}",1)[0]
# A ready native semaphore may immediately park again. Retry each pending
# channel once per GPU-worker pass instead of spinning to a fixed point and
# starving the SubmitList/tick/retire commands that can release dependencies.
assert "for (bool progress = true; progress;)" not in resume
assert "for (const auto& state : pending_native_channels)" in resume
assert "!pusher.HasPendingNativeAcquire() || !pusher.CanDispatch()" in resume
assert resume.index("!pusher.CanDispatch()") < resume.index("pusher.ResumeNativeAcquire()") < resume.index(
    "pusher.DispatchCalls();")
assert "[[nodiscard]] bool CanDispatch() const noexcept" in dma_pusher_h
assert "return ib_enable && !dma_pushbuffer.empty();" in dma_pusher_h
retire=scheduler_cpp.split("void Scheduler::RetireChannel(const ChannelState* old_channel) {",1)[1].split(
    "\n}",1)[0]
for needle in ("std::unique_lock epoch_lock(scheduling_guard);",
               "std::scoped_lock gpu_lock(gpu_submit_guard);",
               "std::scoped_lock pending_lock(pending_guard);",
               "it->second.get() != old_channel",
               "std::erase(pending_native_channels, it->second);",
               "channels.erase(it);"):
    assert needle in retire,needle
release=gpu_cpp.split("void ReleaseChannel(Control::ChannelState& to_release) {",1)[1].split("\n    }",1)[0]
# The canonical Vulkan owner now shares ordered retirement with Linux.
# The separate PS5 dual-backend owner retains its native conditional.
# Check the actual FIFO contract below, not an obsolete platform guard.
assert "#if" not in release and "UNIMPLEMENTED()" not in release
# A draw calls TickWork while holding scheduler leases: a retirement may
# never be published through that inline sync queue. The native worker FIFO
# command holds a shared owner and acknowledges only after actual retirement.
assert "RequestSyncOperation(" not in release and "WaitForSyncOperation(" not in release
assert release.index("const auto owner = FindChannel(channel_id);") < release.index(
    "if (owner.get() != &to_release)") < release.index(
    "gpu_thread.RetireChannelAtBoundary([this, channel_id, owner]")
assert release.index("if (FindChannel(channel_id) != owner)") < release.index(
    "scheduler.RetireChannel(owner.get());") < release.index(
    "renderer->ReadRasterizer()->ReleaseChannel(owner->bind_id);") < release.index(
    "std::scoped_lock lock{channel_mutex};") < release.index(
    "if (it != channels.end() && it->second == owner)") < release.index("channels.erase(it);")
worker_header=(R/"encore-active/eden/src/video_core/gpu_thread.h").read_text()
assert "GPUTickCommand, RetireChannelCommand>" in worker_header
worker_cpp=(R/"encore-active/eden/src/video_core/gpu_thread.cpp").read_text()
assert "PushCommand(RetireChannelCommand{std::move(action)}, true, is_async);" in worker_cpp
assert worker_cpp.index("scheduler.Push(system.GPU()") < worker_cpp.index(
    "std::get_if<RetireChannelCommand>(&next.data)") < worker_cpp.index(
    "retire->action();") < worker_cpp.index(
    "state.signaled_fence.store(next.fence, std::memory_order_release);")
find_channel=gpu_cpp.split("FindChannel(s32 channel_id) {",1)[1].split("\n    }",1)[0]
assert find_channel.index("std::scoped_lock lock{channel_mutex};") < find_channel.index("channels.find(channel_id)")

dtor=nvhost_cpp.split("nvhost_gpu::~nvhost_gpu() {",1)[1].split("\n}",1)[0]
for needle in ("!sessions.empty() && channel_state",
               "system.IsPoweredOn()", "!system.IsShuttingDown()",
               "system.GPU().ReleaseChannel(*channel_state)"):
    assert needle in dtor,needle
assert dtor.index("system.GPU().ReleaseChannel(*channel_state)") < dtor.index(
    "NativeGpuChannelRegistry::Instance().Unbind(channel_state.get())")

# The actual core shutdown retires GPU before kernel.CloseServices. Native
# worker destruction may occur inside that CloseServices call: never use the
# stopped GPU optional, while ordinary guest FD close still drains the queue.
worker_destroy=worker.split("IGpuWorker::~IGpuWorker() {",1)[1].split("\n}",1)[0]
core_shutdown=(R/"encore-active/eden/src/core/core.cpp").read_text().split(
    "void ShutdownMainProcess() {",1)[1].split("\n    bool IsShuttingDown()",1)[0]
assert core_shutdown.index("gpu_core.reset();") < core_shutdown.index("kernel.CloseServices();")
assert "system.IsPoweredOn() && !system.IsShuttingDown()" in worker_destroy
assert worker_destroy.index("system.IsPoweredOn() && !system.IsShuttingDown()") < worker_destroy.index(
    "m_mappings.Mappings().empty()") < worker_destroy.index("system.GPU().WaitForIdle();")
assert worker_destroy.index("system.GPU().WaitForIdle();") < worker_destroy.index(
    "for (const auto& [key, mapping] : m_mappings.Mappings())")


# Channel/TSG enable is one native state. Ounce exposes H:0x0E..0x11;
# NVIDIA TSG enable walks its channels and invokes the same channel enable.
for raw,cmd,state,next_cmd in (
    ("0x0000480EU","0xe","true","0xf"),
    ("0x0000480FU","0xf","false","0x10"),
):
    route=nvhost_cpp.split("case "+cmd+":",1)[1].split("case "+next_cmd+":",1)[0]
    assert "command.raw != "+raw in route
    assert "!input.empty() || !output.empty()" in route
    assert "NativeChannelSetEnabled(fd, "+state+")" in route
for raw,cmd,next_cmd in (
    ("0x00004810U","0x10","0x11"),
    ("0x00004811U","0x11","0x12"),
):
    route=nvhost_cpp.split("case "+cmd+":",1)[1].split("case "+next_cmd+":",1)[0]
    assert "command.raw != "+raw in route
    assert "return NvResult::NotImplemented;" in route
assert "bool native_channel_enabled{};" in nvhost_hdr
assert "SetNativeTsgChannelEnabled(DeviceFD fd, NvCore::SessionId session" in nvhost_hdr
set_direct=nvhost_cpp.split(
    "NvResult nvhost_gpu::NativeChannelSetEnabled(DeviceFD fd, bool enabled) {",1
)[1].split("\n}",1)[0]
for token in ("const std::scoped_lock lock{channel_mutex}",
              "if (!UsesNativeAbi(fd)) return NvResult::NotImplemented",
              "ValidateChannelOwner(fd, program_id)",
              "(void)AdoptPreNativeGpfifo(fd)",
              "native_channel_enabled = enabled"):
    assert token in set_direct,token
set_tsg=nvhost_cpp.split(
    "NvResult nvhost_gpu::SetNativeTsgChannelEnabled(DeviceFD fd, NvCore::SessionId owner,",1
)[1].split("\n}",1)[0]
for token in ("channel->process != tsg->process",
              "!UsesNativeAbi(fd) || !NativeEpochCurrent(fd)",
              "(void)AdoptPreNativeGpfifo(fd)",
              "native_channel_enabled = enabled"):
    assert token in set_tsg,token
# Native legacy ALLOC_GPFIFO_EX/EX2 cannot claim a configured channel from
# zero entries or from a count unsafe for the nvgpu ring-sizing calculation.
# Unlike S2 SETUP_BIND, the legacy ABI permits non-power-of-two counts.
legacy_count=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/native_gpu_submission.h").read_text()
assert "constexpr bool ValidNativeGpfifoLegacyAllocationCount(" in legacy_count
assert "entries != 0 && entries <= (1U << 28)" in legacy_count
# Recent Lichii/upstream GPFIFO hot-path optimization: the five native
# GPU submit dispatch routes (ordinary/kickoff plus S2 retry aliases) opt into
# 512 inline headers. All other NVDRV
# wrappers keep InputCapacity=0, while the copied CommandList avoids a
# redundant zero fill before every header is overwritten.
for token in ("using IoctlInputBuffer = std::conditional_t<",
              "boost::container::small_vector<T, Capacity>",
              "size_t InputCapacity = 0",
              "var_args.resize(num_var_args, boost::container::default_init)",
              "inl_in_var_args.resize(num_inl_in_var_args, boost::container::default_init)",
              "WrapGeneric<FixedArg, VarArg, Null, Null, InputCapacity>",
              "WrapGeneric<FixedArg, Null, InlInVarArg, Null, InputCapacity>"):
    assert token in ioctl_serialization,token
assert "constexpr size_t GpfifoInlineEntries = 512;" in nvhost_cpp
assert nvhost_cpp.count("WrapFixedVariable<GpfifoInlineEntries>(") == 3
assert nvhost_cpp.count("WrapFixedInlIn<GpfifoInlineEntries>(") == 2
assert nvhost_cpp.count(
    "entries.command_lists.resize(params.num_entries, boost::container::default_init);"
) == 2
for retry_opcode in ("0xC0004819U", "0xC018481CU"):
    assert retry_opcode in nvhost_cpp, retry_opcode

# Ampere setup-bind itself makes the channel runnable:
# nvgpu_channel_setup_bind -> ga10b_channel_bind -> nvgpu_channel_enable.
# Ounce relies on that and sends no explicit H:0x0E/TSG ENABLE before the
# first submit. Both legacy GPFIFO alloc entry points must therefore publish
# the native enabled state immediately after Encore's real InitChannel.
for name,next_name in (("AllocGPFIFOEx","AllocGPFIFOEx2"),
                       ("AllocGPFIFOEx2","GetObjectContextClassNumberIndex")):
    alloc=nvhost_cpp.split("NvResult nvhost_gpu::"+name+"(",1)[1].split(
        "NvResult nvhost_gpu::"+next_name if next_name=="AllocGPFIFOEx2" else
        "s32_le nvhost_gpu::GetObjectContextClassNumberIndex",1)[0]
    for token in ("system.GPU().InitChannel(*channel_state, program_id);",
                  "const bool native = UsesNativeAbi(fd);",
                  "pre_native_gpfifo_entries.insert_or_assign(",
                  "native_channel_enabled = true;"):
        assert token in alloc,(name,token)
    assert "ValidNativeGpfifoLegacyAllocationCount(" in alloc
    assert alloc.index("ValidNativeGpfifoLegacyAllocationCount(") < alloc.index(
        "if (channel_state->initialized)")
    assert alloc.index("ValidNativeGpfifoLegacyAllocationCount(") < alloc.index(
        "channel_state->program_id = program_id;")
    # AS BindChannel can legally follow a successful GPFIFO allocation.
    # The deferred branch must publish the NS2 logical runnable state even
    # though physical InitChannel is still gated on a real GMMU.
    deferred=alloc.split("if (!channel_state->memory_manager) {",1)[1].split(
        "system.GPU().InitChannel(*channel_state, program_id);",1)[0]
    for token in ("if (native)",
                  "pre_native_gpfifo_entries.erase(fd);",
                  "pre_native_gpfifo_entries.insert_or_assign(",
                  "native_channel_enabled = true;",
                  "params.fence_out = syncpoint_manager.GetSyncpointFence(channel_syncpoint);",
                  "return NvResult::Success;"):
        assert token in deferred,(name,"deferred",token)
    assert deferred.index("native_channel_enabled = true;") < deferred.index(
        "params.fence_out = syncpoint_manager.GetSyncpointFence(channel_syncpoint);")
    # The immediate (already-bound) branch remains runnable after real init.
    immediate=alloc.split("system.GPU().InitChannel(*channel_state, program_id);",1)[1]
    assert immediate.index("native_channel_enabled = true;") < immediate.index(
        "native_gpfifo_configured = true;") < immediate.index(
        "params.fence_out = syncpoint_manager.GetSyncpointFence(channel_syncpoint);")
    assert deferred.index("native_channel_enabled = true;") < deferred.index(
        "native_gpfifo_configured = true;") < deferred.index(
        "params.fence_out = syncpoint_manager.GetSyncpointFence(channel_syncpoint);")
    assert "if (!channel_state->initialized || channel_state->bind_id < 0)" in immediate
    assert immediate.index("if (!channel_state->initialized || channel_state->bind_id < 0)") < (
        immediate.index("native_gpfifo_configured = true;"))

# CHANNEL_SETUP_BIND is a second native GPFIFO admission path. A
# successful InitChannel must mark it runnable before the first H:0x1B submit.
# Invalid or incomplete binding never publishes this enabled state.
setup_bind=nvhost_cpp.split("NvResult nvhost_gpu::ChannelSetupBind(",1)[1].split(
    "\n}",1)[0]
assert "if (!channel_state || !channel_state->memory_manager ||" in setup_bind
assert "if (channel_state->initialized) return NvResult::AlreadyAllocated;" in setup_bind
for token in ("system.GPU().InitChannel(*channel_state, program_id);",
              "if (!channel_state->initialized || channel_state->bind_id < 0)",
              "return NvResult::InvalidState;",
              "native_channel_enabled = true;",
              "params.work_submit_token = 0;"):
    assert token in setup_bind,token
assert setup_bind.index("system.GPU().InitChannel(*channel_state, program_id);") < setup_bind.index(
    "if (!channel_state->initialized || channel_state->bind_id < 0)") < setup_bind.index(
    "native_channel_enabled = true;") < setup_bind.index(
    "native_gpfifo_configured = true;") < setup_bind.index(
    "params.work_submit_token = 0;")

submit_impl=nvhost_cpp.split("NvResult nvhost_gpu::SubmitGPFIFOImpl(",1)[1].split(
    "\n}",1)[0]
adopt_pre=nvhost_cpp.split("bool nvhost_gpu::AdoptPreNativeGpfifo(DeviceFD fd) {",1)[1].split("\n}",1)[0]
for token in ("pre_native_gpfifo_entries.find(fd)",
              "ValidNativeGpfifoLegacyAllocationCount(allocation->second)",
              "!NativeEpochCurrent(fd)", "native_gpfifo_configured = true;",
              "pre_native_gpfifo_entries.erase(allocation)"):
    assert token in adopt_pre,token
assert "if (!native_gpfifo_configured && AdoptPreNativeGpfifo(fd))" in submit_impl
assert submit_impl.index("AdoptPreNativeGpfifo(fd)") < submit_impl.index("if (!native_channel_enabled)")
assert "if (!native_channel_enabled)" in submit_impl
assert "reason=channel-disabled" in submit_impl
assert "bool native_gpfifo_configured{};" in nvhost_hdr
assert "if (!native_gpfifo_configured)" in submit_impl
assert submit_impl.index("if (!native_channel_enabled)") < submit_impl.index(
    "if (!native_gpfifo_configured)") < submit_impl.index(
    "for (const auto& [other_fd, session_id] : sessions)")

# OunceVK configures both a 3D and a copy /dev/nvhost-gpu channel and
# calls nvQueryEvent(fd, 7) for each. Module::QueryEvent must therefore retain
# the descriptor through virtual dispatch; a device-wide sessions.size()==1
# gate rejects the second valid channel before its first submit.
module_query=(R/"encore-active/eden/src/core/hle/service/nvdrv/nvdrv.cpp").read_text()
nvdevice=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvdevice.h").read_text()
assert "virtual Kernel::KEvent* QueryEvent(DeviceFD fd, u32 event_id)" in nvdevice
fd_fallback=nvdevice.split(
    "virtual Kernel::KEvent* QueryEvent(DeviceFD fd, u32 event_id) {",1
)[1].split("\n    }",1)[0]
assert "(void)fd;" in fd_fallback
assert "return QueryEvent(event_id);" in fd_fallback
module_query_body=module_query.split(
    "NvResult Module::QueryEvent(DeviceFD fd, u32 event_id, Kernel::KEvent*& event) {",1
)[1].split("\n}",1)[0]
assert "itr->second->QueryEvent(fd, event_id)" in module_query_body
assert "itr->second->QueryEvent(event_id)" not in module_query_body
assert "Kernel::KEvent* QueryEvent(DeviceFD fd, u32 event_id) override;" in nvhost_hdr
fd_event=nvhost_cpp.split(
    "Kernel::KEvent* nvhost_gpu::QueryEvent(DeviceFD fd, u32 event_id) {",1
)[1].split("\n}",1)[0]
for token in ("if (event_id == 7)", "UsesNativeAbi(fd)",
              "error_notifier_event", "return QueryEvent(event_id);"):
    assert token in fd_event,token
assert "sessions.size() == 1" not in fd_event
legacy_event=nvhost_cpp.split(
    "Kernel::KEvent* nvhost_gpu::QueryEvent(u32 event_id) {",1
)[1].split(
    "Kernel::KEvent* nvhost_gpu::QueryEvent(DeviceFD fd, u32 event_id)",1
)[0]
for token in ("case 1:", "case 2:", "case 3:"):
    assert token in legacy_event,token
assert "case 7:" not in legacy_event

# Ounce S2 channel EventIdControl is input-only 0x40104812 and carries
# {u32 cmd, u32 QueryEvent id, u64 zero}. The real setup path enables id=2.
# SwitchBrew exposes exactly the three /dev/nvhost-gpu QueryEvent ids 1..3.
# EventIdControl rejects all other ids rather than inventing extra producers.
assert "struct IoctlNativeEventIdControl" in nvhost_hdr
assert "u64_le reserved{}; // Ounce S2 wrapper sends zero" in nvhost_hdr
assert 'static_assert(sizeof(IoctlNativeEventIdControl) == 16' in nvhost_hdr
assert "u32 native_event_enable_mask{};" in nvhost_hdr
event_route=nvhost_cpp.split(
    "case 0x12: { // Switch 2 NVGPU_IOCTL_CHANNEL_EVENT_ID_CONTROL",1
)[1].split("case 0x16:",1)[0]
for token in ("command.raw != 0x40104812U",
              "input.size() != sizeof(IoctlNativeEventIdControl)",
              "!output.empty()",
              "if (!UsesNativeAbi(fd)) return NvResult::NotImplemented",
              "NativeEventIdControl, input, output, fd"):
    assert token in event_route,token
event_ctrl=nvhost_cpp.split(
    "NvResult nvhost_gpu::NativeEventIdControl(IoctlNativeEventIdControl& params, DeviceFD fd) {",1
)[1].split("\n}",1)[0]
for token in ("ValidateChannelOwner(fd, program_id)",
              "cmd > 2 || event_id == 0 || event_id > 3",
              "static_cast<u64>(params.reserved) != 0",
              "case 1:", "sm_exception_breakpoint_int_report_event",
              "case 2:", "sm_exception_breakpoint_pause_report_event",
              "case 3:", "error_notifier_event",
              "native_event_enable_mask &= ~bit",
              "native_event_enable_mask |= bit",
              "GetReadableEvent().Clear(system.Kernel())"):
    assert token in event_ctrl,token
assert "default:\n        // Rejected by the public QueryEvent-id bound above.\n        return NvResult::BadParameter;" in event_ctrl
assert event_ctrl.index("case 2:") < event_ctrl.index(
    "sm_exception_breakpoint_pause_report_event")
assert event_ctrl.count("return NvResult::Success;") == 1

# OunceVK installs H:0x0C before preemption/GPFIFO2. Nintendo's
# channel ABI intentionally does not expose Linux's dma-buf notifier:
# mem!=0 enables internal state, mem==0 disables it, and offset/size are
# ignored. H:0x16/H:0x17 fetch the current error snapshots.
assert 'case 0xc:' in nvhost_cpp
notifier_route=nvhost_cpp.split("case 0xc:",1)[1].split("case 0xd:",1)[0]
assert "SetErrorNotifier, input, output, fd" in notifier_route
notifier=nvhost_cpp.split(
    "NvResult nvhost_gpu::SetErrorNotifier(IoctlSetErrorNotifier& params, DeviceFD fd) {",1
)[1].split("\n}",1)[0]
for token in ("if (!UsesNativeAbi(fd))",
              "ValidateChannelOwner(fd, program_id)",
              "native_error_notifier_initialized = static_cast<u32>(params.mem) != 0",
              "native_error_info = {}",
              "native_error_notification = {}",
              "requires status==0 for a healthy channel",
              "error_notifier_event->GetReadableEvent().Clear(system.Kernel())"):
    assert token in notifier,token
for forbidden in ("nvmap.GetHandle(params.mem)", "handle->Duplicate(true)",
                  "memory.WriteBlock", "native_error_notifier_handle",
                  "params.offset) != 0", "params.size) != 0"):
    assert forbidden not in notifier,forbidden

assert "struct IoctlGetErrorInfo" in nvhost_hdr
assert "std::array<u32_le, 31> info{};" in nvhost_hdr
assert 'static_assert(sizeof(IoctlGetErrorInfo) == 128' in nvhost_hdr
assert "0=healthy; non-zero reports a channel fault" in nvhost_hdr
assert "bool native_error_notifier_initialized{};" in nvhost_hdr
assert "IoctlGetErrorInfo native_error_info{};" in nvhost_hdr
assert "IoctlGetErrorNotification native_error_notification{};" in nvhost_hdr
assert "std::optional<u32> native_error_notifier_handle{};" not in nvhost_hdr

health_info_route=nvhost_cpp.split(
    "case 0x16: { // Switch NVGPU_IOCTL_CHANNEL_GET_ERROR_INFO",1
)[1].split("case 0x17:",1)[0]
for token in ("command.raw != 0x80804816U", "!input.empty()",
              "output.size() != sizeof(IoctlGetErrorInfo)",
              "if (!UsesNativeAbi(fd)) return NvResult::NotImplemented",
              "GetErrorInfo, input, output, fd"):
    assert token in health_info_route,token

health_route=nvhost_cpp.split(
    "case 0x17: { // Switch NVGPU_IOCTL_CHANNEL_GET_ERROR_NOTIFICATION",1
)[1].split("case 0x18:",1)[0]
for token in ("command.raw != 0xC0104817U",
              "sizeof(IoctlGetErrorNotification)",
              "if (!UsesNativeAbi(fd)) return NvResult::NotImplemented",
              "GetErrorNotification, input, output, fd"):
    assert token in health_route,token

health_info=nvhost_cpp.split(
    "NvResult nvhost_gpu::GetErrorInfo(IoctlGetErrorInfo& params, DeviceFD fd) {",1
)[1].split("\n}",1)[0]
health=nvhost_cpp.split(
    "NvResult nvhost_gpu::GetErrorNotification(IoctlGetErrorNotification& params, DeviceFD fd) {",1
)[1].split("\n}",1)[0]
for body in (health_info,health):
    assert "ValidateChannelOwner(fd, program_id)" in body
    assert "if (!native_error_notifier_initialized)" in body
    assert "return NvResult::InvalidState;" in body
assert "params = native_error_info;" in health_info
# Native Ampere producer counters must retire behind a real Vulkan fence,
# independent of GPU fence behavior. Maxwell/NS1 keeps SignalSyncPoint.
fence_manager=(R/"encore-active/eden/src/video_core/fence_manager.h").read_text()
raster_abi=(R/"encore-active/eden/src/video_core/rasterizer_interface.h").read_text()
vulkan_h=(R/"encore-active/eden/src/video_core/renderer_vulkan/vk_rasterizer.h").read_text()
vulkan_cpp=(R/"encore-active/eden/src/video_core/renderer_vulkan/vulkan_rasterizer.cpp").read_text()
native_puller=(R/"encore-active/eden/src/video_core/engines/puller.cpp").read_text()
strict=fence_manager.split("void SignalNativeSyncPoint(u32 value) {",1)[1].split("\n    }",1)[0]
for token in ("CreateFence(false)",
              "syncpoint_manager.IncrementGuest(value);",
              "syncpoint_manager.IncrementHost(value);",
              "fences.emplace(std::move(new_fence), std::move(uncommitted_operations), true)",
              "QueueFence(new_fence)"):
    assert token in strict,token
assert "Settings::IsGPUFenceBehavior" not in strict
assert strict.index("CreateFence(false)") < strict.index("QueueFence(new_fence)") < strict.index(
    "fences.emplace(std::move(new_fence), std::move(uncommitted_operations), true)") < strict.index("syncpoint_manager.IncrementGuest(value);")
assert "syncpoint_manager.IncrementGuest(value, [&]" in strict
assert strict.index("fences.emplace(") < strict.index("syncpoint_manager.IncrementGuest(value, [&]")
handoff = strict.split("syncpoint_manager.IncrementGuest(value, [&] {",1)[1].split("});",1)[0]
assert "queue_lock.unlock();" in handoff and "cv.notify_all();" in handoff
assert "::Eden::RecordGpuFailure(std::current_exception());" in strict
assert "pending_operations" not in fence_manager
assert "virtual bool SignalNativeSyncPoint(u32)" in raster_abi
assert "return false;" in raster_abi.split(
    "virtual bool SignalNativeSyncPoint(u32)",1)[1].split("\n    }",1)[0]
assert "bool SignalNativeSyncPoint(u32 value) override;" in vulkan_h
vulkan_native=vulkan_cpp.split(
    "bool RasterizerVulkan::SignalNativeSyncPoint(u32 value) {",1
)[1].split("\n}",1)[0]
assert "fence_manager.SignalNativeSyncPoint(value);" in vulkan_native
# P0 C797/C7C0/QMD3: a command-accepted guest semaphore cannot become
# visible via Immediate/Fast or a fake backend fence, even when the queue
# awaits it. This check is distinct from the host-side source-backed model.
strict_release=fence_manager.split(
    "void SignalNativeFence(std::function<void()>&& complete) {",1
)[1].split("\n    }",1)[0]
for token in ("CreateFence(false)", "CommitAsyncFlushes();",
              "uncommitted_operations.emplace_back(std::move(complete));",
              "fences.emplace(std::move(new_fence), std::move(uncommitted_operations), true)",
              "QueueFence(new_fence)"):
    assert token in strict_release,token
assert "Settings::IsGPUFenceBehavior" not in strict_release
assert strict_release.index("CreateFence(false)") < strict_release.index(
    "QueueFence(new_fence)") < strict_release.index("fences.emplace(std::move(new_fence), std::move(uncommitted_operations), true)")
assert "::Eden::RecordGpuFailure(std::current_exception());" in strict_release
assert "virtual bool SignalNativeFence(std::function<void()>&&)" in raster_abi
assert "bool SignalNativeFence(std::function<void()>&& func) override;" in vulkan_h
assert "fence_manager.SignalNativeFence(std::move(func));" in vulkan_cpp
host_vulkan_cpp=(R/"encore-active/eden/src/video_core/renderer_vulkan/vk_rasterizer.cpp").read_text()
assert "fence_manager.SignalNativeFence(std::move(func));" in host_vulkan_cpp
assert "fence_manager.SignalNativeSyncPoint(value);" in host_vulkan_cpp
assert native_puller.count("QueueNativeSemaphoreRelease(")==6
assert "SignalNativeFence(std::move(completion))" in native_puller
assert "Native Compute report requires strict Vulkan retirement" in native_puller
# C7C0 long timestamp releases must not use QueryCache's immediate
# low-accuracy payload write: value/timestamp only after a real GPU fence.
native_long_report = native_puller.split(
    "void Puller::ProcessNativeComputeReportSemaphore(", 1
)[1].split("\n}", 1)[0].split(
    "    } else {\n        // C7C0's long report", 1
)[1]
assert "QueueNativeSemaphoreRelease(" in native_long_report
assert "Native Compute timestamp requires strict Vulkan retirement" in native_long_report
assert "Native Compute timestamp report backing revoked after GPU submission" in native_long_report
assert "GetPointer(address + sizeof(u64))" in native_long_report
assert "memory->Write<u64>(address + sizeof(u64), timestamp);" in native_long_report
assert "memory->Write<u64>(address, static_cast<u64>(payload));" in native_long_report
assert "rasterizer->Query(" not in native_long_report
assert "Ampere SEM_EXECUTE requires strict Vulkan retirement" in native_puller
fence_action=native_puller.split(
    "void Puller::ProcessFenceActionMethod(DmaPusher& dma_pusher) {",1
)[1].split("void Puller::ProcessSemaphoreTriggerMethod",1)[0]
native_acquire=fence_action.split(
    "case Puller::FenceOperation::Acquire:",1
)[1].split("case Puller::FenceOperation::Increment:",1)[0]
# A retired Maxwell/NS1 dependency must not synthesize another global Vulkan
# drain. Native NS2 still fails before this legacy path and keeps its parked
# acquire contract.
for token in ("FailNativeSubmission(\"Native GPFIFO FENCE_ACTION acquire unsupported\")",
              "system.Host1x().GetSyncpointManager()",
              "syncpoints.IsReadyHost(syncpoint_id, regs.fence_value)",
              "dma_pusher.rasterizer->ReleaseFences();"):
    assert token in native_acquire, token
assert native_acquire.index("FailNativeSubmission(") < native_acquire.index(
    "IsReadyHost(") < native_acquire.index("ReleaseFences();")
native_increment=fence_action.split(
    "case Puller::FenceOperation::Increment:",1
)[1].split("default:",1)[0]
for token in ("NativeGpuChannelRegistry::Instance().IsNative(",
              "SignalNativeSyncPoint(",
              "Native GPFIFO syncpoint has no strict renderer fence",
              "dma_pusher.rasterizer->SignalSyncPoint("):
    assert token in native_increment,token
assert native_increment.index("SignalNativeSyncPoint(") < native_increment.index(
    "dma_pusher.rasterizer->SignalSyncPoint(")

assert "params = native_error_notification;" in health
# OunceVK checks only H:0x17 status for channel health. A title-wide fatal
# GPU latch therefore maps to NVIDIA's generic robust-channel ERROR status,
# without fabricating a firmware-specific info32/type classification.
for token in ("::Eden::PeekGpuFailure()",
              "constexpr u16 RobustChannelErrorStatus = 0xFFFF;",
              "native_error_notification.status = RobustChannelErrorStatus;",
              "SignalNativeChannelFault(this);"):
    assert token in health,token
assert "error_notifier_event->Signal(self->system.Kernel());" in nvhost_cpp
assert health.index("::Eden::PeekGpuFailure()") < health.index(
    "native_error_notification.status = RobustChannelErrorStatus;") < health.index(
    "params = native_error_notification;")
assert "native_error_notification.info32 =" not in health
assert "native_error_info.type =" not in health
assert "memory.ReadBlock" not in health

# Switch 2 channel preemption-mode ioctl (SwitchBrew 0xC008481F).
# NVIDIA common UAPI permits compute CTA (bit1), and OunceVK's actual
# native 3D setup sends {graphics=0, compute=2} before first GPFIFO submit.
# Store this policy, but keep unsupported GFXP/CILP values fail-closed.
preempt=nvhost_cpp.split("case 0x1f: { // Switch 2 NVGPU_IOCTL_CHANNEL_SET_PREEMPTION_MODE",1)[1].split(
    "case 0x20: // Switch 2 NVGPU_IOCTL_CHANNEL_OPEN",1)[0]
for token in ("command.raw != 0xC008481FU", "input.size() != 8 || output.size() != 8",
              "const std::scoped_lock lock{channel_mutex};", "!UsesNativeAbi(fd)",
              "ValidateChannelOwner(fd, program_id)", "std::array<u32_le, 2> modes{}",
              "constexpr u32 NativeWfiBit = 1u;", "constexpr u32 NativeComputeCtaBit = 2u;",
              "compute_mode & ~(NativeWfiBit | NativeComputeCtaBit)",
              "native_graphics_preemption_mode = graphics_mode",
              "native_compute_preemption_mode = compute_mode",
              "return NvResult::NotImplemented;",
              "std::memcpy(output.data(), modes.data(), sizeof(modes));"):
    assert token in preempt,token
assert "u32 native_graphics_preemption_mode{};" in nvhost_hdr
assert "u32 native_compute_preemption_mode{};" in nvhost_hdr
assert preempt.index("ValidateChannelOwner(fd, program_id)") < preempt.index(
    "const u32 graphics_mode") < preempt.index(
    "native_compute_preemption_mode = compute_mode") < preempt.index(
    "std::memcpy(output.data(), modes.data(), sizeof(modes));")


# Zero remains no-change; bit0 is WFI and compute bit1 is CTA. Other
# graphics/compute bits are not silently accepted by Encore.
assert '#include <array>' in nvhost_cpp
assert "(graphics_mode & ~NativeWfiBit) != 0" in preempt
assert "(compute_mode & ~(NativeWfiBit | NativeComputeCtaBit)) != 0" in preempt


# NS2 fixed GPU views must not overwrite pinned resources, and a
# FreeSpace followed by UnmapBuffer must not dereference a retired map.
map_ex=as_cpp.split("NvResult nvhost_as_gpu::MapBufferEx(IoctlMapBufferEx& params) {",1)[1].split(
    "\n}",1)[0]
free_map=as_cpp.split("bool nvhost_as_gpu::FreeMappingLocked(u64 offset) noexcept {",1)[1].split(
    "\n}",1)[0]
unmap=as_cpp.split("NvResult nvhost_as_gpu::UnmapBuffer(IoctlUnmapBuffer& params) {",1)[1].split(
    "\n}",1)[0]
for needle in (
    "NativeGpuProcessRegistry::Instance().Contains(m_native_process)",
    "native_view = handle->SnapshotNativeRange(0, 0);",
    "container.GetSession(native_view->session_id)",
    "!native_view || !owner || owner->process != m_native_process",
    "mapping_map.lower_bound(address)",
    "std::prev(next)->second.size > address - std::prev(next)->first",
):
    assert needle in map_ex, needle
assert map_ex.index("mapping_map.lower_bound(address)") < map_ex.index(
    "const DAddr pinned = nvmap.PinHandle")
assert "map_buffer_offsets.erase(offset);" in free_map
assert free_map.index("mapping_map.erase(offset);") < free_map.index(
    "map_buffer_offsets.erase(offset);")
assert "if (it == mapping_map.end()) {" in unmap
assert unmap.index("if (it == mapping_map.end()) {") < unmap.index(
    "auto const mapping = it->second;")
assert "map_buffer_offsets.erase(offset_it);" in unmap

# Both Maxwell and Ampere dynamic GPU mappings reserve ceil(bytes/page).
# The native and portable retirement branches must return the same VA units.
native_unmap, legacy_unmap = unmap.split(
    "        if (!mapping.fixed) {", 2)[1:]
assert "Common::AlignUp(mapping.size, u64{page_size})" in native_unmap
assert "u32(rounded >> page_bits)" in native_unmap
assert "const u64 rounded_size = Common::AlignUp(" in legacy_unmap
assert "mapping.size, mapping.big_page ? vm.big_page_size : VM::YUZU_PAGESIZE);" in legacy_unmap
assert "u32(rounded_size >> page_size_bits)" in legacy_unmap
assert legacy_unmap.index("Common::AlignUp(") < legacy_unmap.index("allocator.Free(")
assert "rounded_size = native" not in legacy_unmap
# FreeSpace must retire PTEs before recycling backing on either ABI.
legacy_free = free_map.split("        if (native) {", 1)[1].split(
    "            return true;\n        }", 1)[1]
assert legacy_free.index("gmmu->Unmap(") < legacy_free.index("allocator.Free(") < legacy_free.index("nvmap.UnpinHandle(")
# Explicit unmap removes the fixed-allocation reverse index on NS1 too.
assert "if (mapping.fixed) {\n            auto owner = NativeGpuAllocation::FindContaining(" in legacy_unmap
assert legacy_unmap.index("mappings.erase(") < legacy_unmap.index("nvmap.UnpinHandle(")
for page in (0x1000,0x20000):
    for size in (1,page-1,page,page+1,page*2-1,page*2):
        reserved=(size+page-1)//page
        freed=((size+page-1)&~(page-1))//page
        assert reserved == freed


# Native NS2 sparse 4K ioctl allocates only guest GPU VA, never
# unvalidated physical backing. Fixed overlaps and OOM are rejected before
# publication; NS1 continues along the original small-sparse rejection.
alloc=as_cpp.split("NvResult nvhost_as_gpu::AllocateSpace(IoctlAllocSpace& params) {",1)[1].split(
    "\n}",1)[0]
native_sparse=alloc.split("const bool small_sparse =",1)[1].split(
    'UNIMPLEMENTED_MSG("Sparse small pages are not implemented!");',1)[0]
for needle in (
    "NativeGpuProcessRegistry::Instance().Contains(m_native_process)",
    "params.pages == 0",
    "allowed_flags",
    "allocator.GetVAStart()",
    "allocator.GetVALimit()",
    "size > limit_va - address",
    "allocation_map.lower_bound(address)",
    "mapping_map.lower_bound(address)",
    "allocator.AllocateFixed(first_page, params.pages)",
    "allocator.Allocate(params.pages)",
    "allocation_map.try_emplace(",
    "gmmu->MapSparse(address, size, false);",
    "catch (const std::bad_alloc&)",
    "allocation_map.erase(address)",
    "allocator.Free(first_page, params.pages)",
):
    assert needle in native_sparse, needle
assert native_sparse.index("allocation_map.try_emplace(") < native_sparse.index(
    "gmmu->MapSparse(address, size, false);")
assert native_sparse.index("gmmu->MapSparse(address, size, false);") < native_sparse.index(
    "params.offset = address;")
assert alloc.index("const bool small_sparse =") < alloc.index(
    'UNIMPLEMENTED_MSG("Sparse small pages are not implemented!");')

# GetVARegions1/3 serialize 64-bit byte offsets from u32 page indexes.
# The old u32-first shift wrapped the 16-GiB GA10F big-page region to 0.
va_regions=as_cpp.split("void nvhost_as_gpu::GetVARegionsImpl(IoctlGetVaRegions& params) {",1)[1].split(
    "\n}",1)[0]
assert ".offset = static_cast<u64>(vm.small_page_allocator->GetVAStart()) << VM::PAGE_SIZE_BITS," in va_regions
assert ".offset = static_cast<u64>(vm.big_page_allocator->GetVAStart()) << vm.big_page_size_bits," in va_regions
for accessor in ("GetVARegions1", "GetVARegions3"):
    block=as_cpp.split("NvResult nvhost_as_gpu::"+accessor+"(",1)[1].split("\n}",1)[0]
    assert "GetVARegionsImpl(params);" in block
native_big_page_index=(1<<34)>>17
assert (native_big_page_index<<17)==(16<<30)
assert ((native_big_page_index<<17)&0xFFFFFFFF)==0


# Native GPU topology and engine/runlist discovery must not leak through
# the shared NVDRV ioctl3 device into a Maxwell/NS1 session. Guard after
# the exact NS2 command-number check, before copying any response bytes.
ctrl_gpu = (R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_ctrl_gpu.cpp").read_text()
native_info = ctrl_gpu.split("if (command.raw != 0xC010471FU) break;", 1)[1].split("case 0x13: {", 1)[0]
native_vsms = ctrl_gpu.split("if (command.raw != 0xC0084713U) break;", 1)[1].split("default:", 1)[0]
for branch, use in ((native_info, "engine"), (native_vsms, "vsms")):
    assert "if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;" in branch, use
    assert branch.index("if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;") < branch.index(
        "return NvResult::Success;"), use


# Shared native GPU VA allocator: upstream Lichii #1896/#1911 repairs
# FIFO-free holes, fixed-block skipping, and last-block/limit exhaustion.
allocator_cpp = (R/"sources/eden/src/common/address_space.inc").read_text()
allocator_path = allocator_cpp.split("ALLOC_MEMBER(VaType)::Allocate(VaType size) {", 1)[1].split(
    "ALLOC_MEMBER(void)::AllocateFixed(", 1)[0]
for token in ("std::upper_bound(", "std::prev(", "block->Unmapped()",
              "current_linear_alloc_end", "find_free(virt_start)",
              "this->MapLocked(alloc_start, true, size, {});"):
    assert token in allocator_path, token
assert allocator_cpp.count("blocks.erase(block_start_successor, block_end_successor);") >= 1
assert "if (virt + size == current_linear_alloc_end)" in allocator_cpp

# Worker 211/214 and native image immediate VA rollback must not allocate.
# Mapping may insert at most two blocks; reserve four before mapping and
# only grow on free if fewer than two remain. Preserve amortized growth.
_reserve4 = "this->blocks.capacity() - this->blocks.size() < 4"
_reserve2 = "this->blocks.capacity() - this->blocks.size() < 2"
_alloc_body = allocator_cpp.split("ALLOC_MEMBER(VaType)::Allocate(VaType size) {", 1)[1].split(
    "ALLOC_MEMBER(void)::AllocateFixed(", 1)[0]
_fixed_body = allocator_cpp.split(
    "ALLOC_MEMBER(void)::AllocateFixed(VaType virt, VaType size) {", 1)[1].split(
    "ALLOC_MEMBER(void)::Free(", 1)[0]
_free_body = allocator_cpp.split(
    "ALLOC_MEMBER(void)::Free(VaType virt, VaType size) {", 1)[1].split(
    "} // namespace Common", 1)[0]
assert _alloc_body.index(_reserve4) < _alloc_body.index("current_linear_alloc_end =")
assert _alloc_body.index(_reserve4) < _alloc_body.index("MapLocked(")
assert _fixed_body.index(_reserve4) < _fixed_body.index("MapLocked(")
assert _free_body.index(_reserve2) < _free_body.index("UnmapLocked(")
for body, minimum in ((_alloc_body, 4), (_fixed_body, 4), (_free_body, 2)):
    assert f"std::max<size_t>({minimum}, this->blocks.size() / 2)" in body
    assert body.count("this->blocks.reserve(") == 1

# Native GA10F GPU AS consolidation. This source-only contract captures
# the reviewed pending 40-byte remap, real mapped VA owner, physical-page
# alignment, failure-safe pin publication and GSV video image retirement.
# It must not be mistaken for an actual native PS5 build or guest frame.
from pathlib import Path as _Path
_as_runtime = (_Path(__file__).resolve().parents[1] /
    "encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.cpp").read_text()
_as_header = (_Path(__file__).resolve().parents[1] /
    "encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.h").read_text()
_va_layout = (_Path(__file__).resolve().parents[1] /
    "encore-active/eden/src/core/hle/service/nvdrv/devices/native_gpu_va_layout.h").read_text()
_native_gpu = (_Path(__file__).resolve().parents[1] /
    "encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_gpu.cpp").read_text()
_ctrl_gpu = (_Path(__file__).resolve().parents[1] /
    "encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_ctrl_gpu.cpp").read_text()
_gsv = (_Path(__file__).resolve().parents[1] /
    "encore-active/eden/src/core/hle/service/am/service/graphics_supervisor.cpp").read_text()
for marker in ("case 0x4: {", "case 0x7: {", "case 0xa: {",
               "case 0xc: {", "case 0xd: {",
               "native_sparse_pins.merge(newly_pinned);",
               "if ((u32{entry.flags} & 0x7000U) == 0)",
               "PoisonNativeAddressSpace();",
               "system.GPU().WaitForIdle();"):
    assert marker in _as_runtime, marker
assert "std::atomic_bool native_sparse_poisoned{};" in _as_header
assert "split > end" in _va_layout
assert "std::bad_alloc" in _native_gpu
assert "if (!UsesNativeAbi(fd)) return NvResult::NotImplemented;" in _ctrl_gpu
assert "system.GPU().WaitForIdle();" in _gsv

# Exactly one native GPU idle drain for the retirement ioctls.
# A:3/A:5 delegate to their own locking-aware method guards, instead
# of issuing a second WaitForIdle before forwarding.
_ioctl_as = _as_runtime.split("NvResult nvhost_as_gpu::Ioctl1(",1)[1].split(
    "\nNvResult nvhost_as_gpu::Ioctl2(",1)[0]
for cmd, next_cmd, fn in (("0x3", "0x4", "FreeSpace"),
                          ("0x5", "0x6", "UnmapBuffer")):
    part = _ioctl_as.split(f"case {cmd}:",1)[1].split(f"case {next_cmd}:",1)[0]
    assert "system.GPU().WaitForIdle();" not in part,(cmd,"duplicate wait")
    assert f"&nvhost_as_gpu::{fn}" in part,(cmd,fn)
    method = _as_runtime.split(f"NvResult nvhost_as_gpu::{fn}(",1)[1].split(
        "std::scoped_lock lock(mutex);",1)[0]
    assert "system.GPU().WaitForIdle();" in method,(fn,"missing barrier")

# A failed GMMU MapSparse followed by failed Unmap is a partially
# committed GPU page table. Both native sparse allocator branches must
# quarantine BEFORE returning, keeping the VA ledger/pins reserved.
_allocate_block = _as_runtime.split("NvResult nvhost_as_gpu::AllocateSpace(",1)[1].split(
    "\n}",1)[0]
for allocator_name in ("first_page", "start_page"):
    rollback = (
        "allocation_map.erase(address);\n"
        f"                allocator.Free({allocator_name}, params.pages);"
    )
    # The regular native allocator can erase the same ledger entry in
    # its earlier try_emplace failure path. Inspect the FINAL rollback tied
    # to failed MapSparse, not that unrelated pre-publication cleanup.
    rollback_offset = _allocate_block.rindex(rollback)
    failure = _allocate_block.rfind("} catch (const std::bad_alloc&) {", 0,
                                  rollback_offset)
    assert failure >= 0,allocator_name
    error_block = _allocate_block[failure:rollback_offset]
    # GMMU rollback attempt precedes the inner catch that quarantines it.
    unmap = _allocate_block.rfind("gmmu->Unmap(address, size);", 0, failure)
    assert unmap >= 0 and failure - unmap < 150,allocator_name
    assert "PoisonNativeAddressSpace();" in error_block,allocator_name
    assert error_block.index("PoisonNativeAddressSpace();") < error_block.index(
        "return NvResult::InvalidState;"),allocator_name

# Native AllocSpace must reject any page size other than 4K or its
# negotiated big-page size before reserving the FlatAllocator page count.
# Otherwise the declared GMMU span can exceed the actual VA reservation.
_alloc = _as_runtime.split("NvResult nvhost_as_gpu::AllocateSpace(IoctlAllocSpace& params) {",1)[1].split(
    "\n}",1)[0]
_native_non_sparse = _alloc.split("const bool big = params.page_size == vm.big_page_size;",1)[0]
for marker in ("params.page_size != VM::YUZU_PAGESIZE",
               "params.page_size != vm.big_page_size",
               "vm.small_page_allocator",
               "vm.big_page_allocator"):
    assert marker in _native_non_sparse,marker
assert _native_non_sparse.index("params.page_size != VM::YUZU_PAGESIZE") < len(_native_non_sparse)


# Native retirement must drain GPU readers before GMMU unmap or
# NvMap unpin; do it outside the AS mutex to avoid blocking the worker.
for name in ("FreeSpace", "UnmapBuffer"):
    block = _as_runtime.split("NvResult nvhost_as_gpu::" + name + "(", 1)[1].split(
        "std::scoped_lock lock(mutex);", 1)[0]
    for marker in ("NativeGpuProcessRegistry::Instance().Contains(m_native_process)",
                   "system.IsPoweredOn() && !system.IsShuttingDown()",
                   "system.GPU().WaitForIdle();"):
        assert marker in block, (name, marker)
    assert block.index("system.GPU().WaitForIdle();") < len(block)


# Preserve public NVDRV A:0x0C mapping-kind coverage for both direct
# NvMap views and sparse remap pins. The two valid ownership domains are
# disjoint; preflight the entire sparse range before the first GMMU mutation.
_mod_kind = _as_runtime.split("NvResult nvhost_as_gpu::ModifyNativeKind(u64 address, u64 size, u8 kind) {",1)[1].split(
    "\n}",1)[0]
for marker in ("mapping_map.upper_bound(address)",
               "NativeGpuAllocation::FindContaining(",
               "native_sparse_regions.upper_bound(address)",
               "native_sparse_mappings.Ranges()",
               "native_sparse_pins.find(range.handle)",
               "NativePinnedPhysicalSpan(pin->second, source, length)",
               "static_cast<Tegra::PTEKind>(kind), big_page)",
               "PoisonNativeAddressSpace();"):
    assert marker in _mod_kind, marker
assert _mod_kind.index("while (cursor < end) {") < _mod_kind.index(
    "\n    cursor = address;") < _mod_kind.index("gmmu->Map(cursor,")



# Native repeated ALLOC_AS_EX on the same authenticated descriptor
# fails as a guest ioctl error before the legacy Maxwell host assertion.
_alloc_as = _as_runtime.split("NvResult nvhost_as_gpu::AllocAsEx(IoctlAllocAsEx& params) {",1)[1].split(
    "\n}",1)[0]
_repeat = _alloc_as.split("if (vm.initialised) {",1)[1].split(
    "\n    }",1)[0]
assert _repeat.index("NativeGpuProcessRegistry::Instance().Contains(m_native_process)") < _repeat.index(
    "return NvResult::InvalidState;") < _repeat.index(
    'ASSERT_MSG(false, "Cannot initialise an address space twice!");')


# Preserve the public source contracts when the individual A:14 and A:0xD
# remap ledgers are consolidated into one native sparse pin owner.
_as_ioctl = _as_runtime.split(
    "NvResult nvhost_as_gpu::Ioctl1(DeviceFD fd, Ioctl command,",1)[1].split(
    "\nNvResult nvhost_as_gpu::Ioctl2(",1)[0]
for marker in ("case 0xc: {", "command.raw != 0xC020410CU",
               "static_assert(sizeof(NativeModify) == 32)",
               "const auto status = ModifyNativeKind(",
               "case 0xd: {",
               "(command.raw & 0xC000FFFFU) != 0xC000410DU",
               "sizeof(NativeSparseRemapEntry)",
               "const auto status = RemapNativeSparse(entries);"):
    assert marker in _as_ioctl,marker
assert _as_ioctl.index("system.GPU().WaitForIdle();", _as_ioctl.index("case 0xc: {")) < (
    _as_ioctl.index("const auto status = ModifyNativeKind("))
assert _as_ioctl.index("system.GPU().WaitForIdle();", _as_ioctl.index("case 0xd: {")) < (
    _as_ioctl.index("const auto status = RemapNativeSparse(entries);"))
# Both legacy A:14 and native A:0xD must converge on the single
# transaction protecting intermediate and final NvMap pins.
_remap = _as_runtime.split(
    "NvResult nvhost_as_gpu::RemapNativeSparse(",1)[1].split("\n}",1)[0]
for marker in ("updated = native_sparse_mappings;",
               "updated.Replace(*range);",
               "mapping_map.lower_bound(range->address)",
               "needed = retained;",
               "newly_pinned.try_emplace(handle, DAddr{})",
               "NativePinnedPhysicalSpan(pinned, range.source_offset, range.size)",
               "native_sparse_pins.merge(newly_pinned);",
               "gmmu->MapSparse(range.address, range.size, big_page_ranges[i]);",
               "PoisonNativeAddressSpace();",
               "native_sparse_mappings = std::move(updated);",
               "nvmap.UnpinHandle(it->first);"):
    assert marker in _remap,marker
assert _remap.index("updated = native_sparse_mappings;") < _remap.index(
    "newly_pinned.try_emplace(handle, DAddr{})") < _remap.index(
    "native_sparse_pins.merge(newly_pinned);") < _remap.index(
    "native_sparse_mappings = std::move(updated);")
# Big-page and 4K sparse allocations must share a type-correct
# allocator and never publish an unsupported page size.
_alloc = _as_runtime.split("NvResult nvhost_as_gpu::AllocateSpace(",1)[1].split(
    "\n}",1)[0]
for marker in ("const bool small_sparse =", 
               "params.page_size != VM::YUZU_PAGESIZE &&",
               "params.page_size != vm.big_page_size)",
               "auto& allocator = big ? *vm.big_page_allocator : *vm.small_page_allocator;",
               "allocation_map.try_emplace(",
               "gmmu->MapSparse(address, size, big);"):
    assert marker in _alloc,marker
assert _alloc.index("params.page_size != vm.big_page_size)") < _alloc.index(
    "auto& allocator = big ? *vm.big_page_allocator : *vm.small_page_allocator;")

print("NS2_GPU_IDENTITY_MAPPING_SOURCE_PASS sub101=identity replay=as_import vm_id=opaque sub102=all_owned_unmap as_fd_close=nvdrv_owned session=retained retire=gpu-worker shutdown=guarded")


# The shared PS5 scheduler/NVDRV owner also serves Maxwell/NS1. Closing the
# guest GPU FD must retire the exact ChannelState instead of leaving its
# DmaPusher/engine payload reachable until process-wide GPU destruction.
scheduler_h=(R/"encore-active/eden/src/video_core/control/scheduler.h").read_text()
scheduler_cpp=(R/"encore-active/eden/src/video_core/control/scheduler.cpp").read_text()
gpu_cpp=(R/"encore-active/eden/src/video_core/gpu_vulkan.cpp").read_text()
nvhost_cpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_gpu.cpp").read_text()
assert "void RetireChannel(const ChannelState* old_channel);" in scheduler_h
retire=scheduler_cpp.split("void Scheduler::RetireChannel(const ChannelState* old_channel) {",1)[1].split(
    "\n}\n",1)[0]
for needle in ("std::unique_lock epoch_lock(scheduling_guard);",
               "std::scoped_lock gpu_lock(gpu_submit_guard);",
               "std::scoped_lock pending_lock(pending_guard);",
               "it->second.get() != old_channel",
               "std::erase(pending_native_channels, it->second);",
               "channels.erase(it);"):
    assert needle in retire,needle

# Early NVDRV FD close can arrive before any GPU bind; never compare an
# indeterminate current_channel pointer against the retiring owner.
assert "Tegra::Control::ChannelState* current_channel{};" in gpu_cpp
assert "s32 bound_channel{-1};" in gpu_cpp
release=gpu_cpp.split("void ReleaseChannel(Control::ChannelState& to_release) {",1)[1].split(
    "\n    /// Binds a renderer to the GPU.",1)[0]
# The dual native build selects gpu_gl_native.cpp even for Vulkan gameplay.
# Verify BOTH maintained owners; the selected one must not regress to a stub.
for gpu_owner in (gpu_cpp, (R/"encore-active/eden/src/video_core/gpu_gl_native.cpp").read_text()):
    assert "Tegra::Control::ChannelState* current_channel{};" in gpu_owner
    assert "s32 bound_channel{-1};" in gpu_owner
    release=gpu_owner.split("void ReleaseChannel(Control::ChannelState& to_release) {",1)[1].split(
        "\n    /// Binds a renderer to the GPU.",1)[0]
    for needle in ("const s32 channel_id = to_release.bind_id;",
                   "const auto owner = FindChannel(channel_id);",
                   "if (owner.get() != &to_release)",
                   "gpu_thread.RetireChannelAtBoundary([this, channel_id, owner]",
                   "if (FindChannel(channel_id) != owner)",
                   "scheduler.RetireChannel(owner.get());",
                   "renderer->ReadRasterizer()->ReleaseChannel(owner->bind_id);",
                   "std::scoped_lock lock{channel_mutex};",
                   "if (it != channels.end() && it->second == owner)",
                   "channels.erase(it);"):
        assert needle in release, needle
    assert "RequestSyncOperation(" not in release and "WaitForSyncOperation(" not in release
    assert release.index("scheduler.RetireChannel(owner.get());") < release.index(
        "renderer->ReadRasterizer()->ReleaseChannel(owner->bind_id);") < release.index(
        "std::scoped_lock lock{channel_mutex};") < release.index("channels.erase(it);")
    assert "if (current_channel == owner.get()) {" in release
    assert "current_channel = nullptr;" in release
    assert "bound_channel = -1;" in release
    if gpu_owner == gpu_cpp:
        assert "UNIMPLEMENTED()" not in release
        assert "#if" not in release, "canonical host must retire channels through the same FIFO boundary"
    assert "std::atomic<u64> last_sync_fence{};" in gpu_owner
    assert "last_sync_fence.load(std::memory_order_acquire)" in gpu_owner
    assert "current_sync_fence.load(std::memory_order_acquire)" in gpu_owner
    assert "std::make_shared<std::vector<u8>>()" in gpu_owner
    assert "if (CurrentSyncRequestFence() < wait_fence)" in gpu_owner
print("NS1_PREBIND_GPU_CLOSE_SOURCE_PASS initialized_pointer=1 unbound_close=1")

# Final-FD retirement must never prevent Module::Close from erasing the FD,
# and the destructor fallback must remain noexcept in practice. A failed GPU
# worker is already a latched fatal condition; record it and continue cleanup.
module_cpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/nvdrv.cpp").read_text()
on_close=nvhost_cpp.split("void nvhost_gpu::OnClose(DeviceFD fd) {",1)[1].split("\n}\n",1)[0]
dtor=nvhost_cpp.split("nvhost_gpu::~nvhost_gpu() {",1)[1].split("\n}\n",1)[0]
for block in (on_close,dtor):
    assert "try {" in block
    assert "system.GPU().ReleaseChannel(*channel_state);" in block
    assert "catch (...) {" in block
    assert "::Eden::RecordGpuFailure(std::current_exception());" in block
assert on_close.index("sessions.erase(fd);") < on_close.index("try {")
close_body=module_cpp.split("NvResult Module::Close(DeviceFD fd) {",1)[1].split(
    "\n}\n",1)[0]
assert close_body.index("try {") < close_body.index("itr->second->OnClose(fd);")
assert close_body.count("open_files.erase(itr);") >= 2
catch_tail=close_body.split("catch (...) {",1)[1]
assert catch_tail.index("open_files.erase(itr);") < catch_tail.index("throw;")
assert close_body.index("itr->second->OnClose(fd);") < close_body.rindex(
    "open_files.erase(itr);")
assert '#include "gpu_failure.h"' in nvhost_cpp
print("NS1_NVDRV_CLOSE_EXCEPTION_SAFE_PASS final_fd=1 destructor_noexcept=1 "
      "failure_latched=1 module_erase_reachable=1 generic_close_rollback=1")

# Module::Open publishes builder-owned devices before device-specific OnOpen.
# A thrown OnOpen must erase that published FD for both known and stub devices.
open_body=module_cpp.split(
    "DeviceFD Module::Open(const std::string& device_name, NvCore::SessionId session_id) {",1)[1].split(
    "\n}\n\nNvResult Module::Ioctl1",1)[0]
assert open_body.count("device->OnOpen(session_id, fd);") == 2
assert open_body.count("catch (...) {") >= 2
assert open_body.count("open_files.erase(fd);") >= 2
for fragment in open_body.split("device->OnOpen(session_id, fd);")[1:]:
    assert "open_files.erase(fd);" in fragment.split("return fd;",1)[0]
print("NS1_NVDRV_OPEN_ROLLBACK_SOURCE_PASS known_device=1 stub_device=1 "
      "failed_onopen_unpublished=1")




on_close=nvhost_cpp.split("void nvhost_gpu::OnClose(DeviceFD fd) {",1)[1].split("\n}\n",1)[0]
for needle in ("sessions.erase(fd);",
               "sessions.empty() && channel_state",
               "system.IsPoweredOn() && !system.IsShuttingDown()",
               "system.GPU().ReleaseChannel(*channel_state);"):
    assert needle in on_close,needle
assert on_close.index("sessions.erase(fd);") < on_close.index(
    "sessions.empty() && channel_state") < on_close.index(
    "system.GPU().ReleaseChannel(*channel_state);")

dtor=nvhost_cpp.split("nvhost_gpu::~nvhost_gpu() {",1)[1].split("\n}\n",1)[0]
for needle in ("!sessions.empty() && channel_state",
               "system.IsPoweredOn() && !system.IsShuttingDown()",
               "system.GPU().ReleaseChannel(*channel_state);",
               "NativeGpuChannelRegistry::Instance().Unbind(channel_state.get());",
               "syncpoint_manager.FreeSyncpoint(channel_syncpoint);"):
    assert needle in dtor,needle
assert "channel_state->address_space_owner" not in dtor
assert dtor.index("system.GPU().ReleaseChannel(*channel_state);") < dtor.index(
    "NativeGpuChannelRegistry::Instance().Unbind(channel_state.get())") < dtor.index(
    "syncpoint_manager.FreeSyncpoint(channel_syncpoint);")
print("NS1_MAXWELL_CHANNEL_RETIRE_SOURCE_PASS exact_epoch=1 worker_order=1 "
      "pending_wait_removed=1 rasterizer_release=1 final_fd_close=1 "
      "destructor_fallback=1 shutdown_guard=1")


# Maxwell/NS1 uses the same AS BindChannel owner. A raw MemoryManager pointer
# cannot outlive an early AS-FD close, so retain the exact AS object and the
# same existing NvCore session until ChannelState payload teardown completes.
as_h=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.h").read_text()
as_cpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.cpp").read_text()
channel_h=(R/"encore-active/eden/src/video_core/control/channel_state.h").read_text()
container_h=(R/"encore-active/eden/src/core/hle/service/nvdrv/core/container.h").read_text()
container_cpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/core/container.cpp").read_text()
assert "public std::enable_shared_from_this<nvhost_as_gpu>" in as_h
assert channel_h.index("std::shared_ptr<void> address_space_owner{};") < channel_h.index(
    "std::optional<Payload> payload;")
assert "bool RetainSession(SessionId id, const Kernel::KProcess* process);" in container_h
retain=container_cpp.split(
    "bool Container::RetainSession(SessionId id, const Kernel::KProcess* process) {",1)[1].split(
    "\n}\n",1)[0]
for token in ("session_guard", "impl->sessions.size()", "session.is_active",
              "session.process != process", "session.ref_count <= 0",
              "std::numeric_limits<s32>::max()", "++session.ref_count;"):
    assert token in retain,token
assert "std::optional<NvCore::SessionId> m_nv_session{};" in as_h
assert "bool m_channel_session_retained{};" in as_h
assert "m_nv_session = session_id;" in as_cpp
as_bind=as_cpp.split("NvResult nvhost_as_gpu::BindChannel(IoctlBindChannel& params) {",1)[1].split(
    "\n}\n",1)[0]
for token in ("auto owner = weak_from_this().lock();",
              "container.RetainSession(*m_nv_session, m_native_process)",
              "m_channel_session_retained = true;",
              "channel.address_space_owner = std::move(owner);",
              "channel.memory_manager = gmmu.get();"):
    assert token in as_bind,token
assert as_bind.index("container.RetainSession(*m_nv_session, m_native_process)") < as_bind.index(
    "channel.address_space_owner = std::move(owner);") < as_bind.index(
    "channel.memory_manager = gmmu.get();")
as_dtor=as_cpp.split("nvhost_as_gpu::~nvhost_as_gpu() {",1)[1].split(
    "\n}\n",1)[0]
assert as_dtor.index("native_sparse_pins.clear();") < as_dtor.index(
    "container.CloseSession(*m_nv_session);") < as_dtor.index(
    "m_native_process->Close(system.Kernel());")
print("NS1_MAXWELL_AS_LEASE_SOURCE_PASS owner_before_payload=1 exact_session=1 "
      "pins_before_session_close=1 no_new_asid=1")


# Worker 211 overlays one 214 reservation without taking a second VA owner.
# 216 remains physically exclusive and 213 restores sparse PTE state.
_overlay_worker = worker.split("void IGpuWorker::NormalMapGpuMemory4K(",1)[1].split(
    "void IGpuWorker::CreateSparseRegion(",1)[0]
for marker in (
    "m_mappings.SparseReservationPageShift(",
    "auto& ledger = sparse_overlay ? m_sparse_overlays : m_mappings;",
    "request->cache != 0",
    "m_sparse_overlays.CanModify(*request)",
    "m_sparse_overlays.CanUnmap(*request)",
):
    assert marker in _overlay_worker, marker
assert "GpuWorkerProtocol::MappingLedger m_sparse_overlays;" in worker_hdr
assert "SparseReservationPageShift(" in worker_protocol

_overlay_as = as_cpp.split("NvResult nvhost_as_gpu::MapNative4K(",1)[1].split(
    "\nNvResult nvhost_as_gpu::MapNativeImage(",1)[0]
for marker in (
    "bool sparse_overlay = false;",
    "native_sparse_mappings.Ranges()",
    "if (current.handle) return NvResult::BadParameter;",
    "Mapping(handle_id, pinned + source, address, size,",
    "true, false, sparse_overlay, gpu_cacheable)",
    "gmmu->MapSparse(address, size, false);",
):
    assert marker in _overlay_as, marker
_overlay_unmap = as_cpp.split("NvResult nvhost_as_gpu::UnmapNative4K(",1)[1].split(
    "\nNvResult nvhost_as_gpu::ModifyNativeKind(",1)[0]
assert "if (mapping->second.sparse_alloc)" in _overlay_unmap
assert _overlay_unmap.index("gmmu->MapSparse(address, size, false);") < _overlay_unmap.index(
    "nvmap.UnpinHandle(mapping->second.handle);")
assert "bool gpu_cacheable : 1;" in as_h
print("NS2_WORKER_211_SPARSE_OVERLAY_SOURCE_PASS cacheability=retained "
      "214_va_owner=preserved 216_exclusive=1 213_restores_sparse=1")

# Worker teardown cannot drop physical backing after a failed drain or identity unmap.
assert "catch (...)" in teardown.split("system.GPU().WaitForIdle();", 1)[1].split("// A failed native", 1)[0]
assert "::Eden::RecordGpuFailure(std::current_exception());" in teardown
identity_teardown = teardown.split("for (const u32 memory_id : m_memory)",1)[1].split("// The sparse reservations",1)[0]
assert "if (!as || as->UnmapNative4K" in identity_teardown
assert identity_teardown.index("m_quarantined_nv_session = true;") < identity_teardown.index("identity->RemoveSpace(as_id);")
assert "R_UNLESS(!m_quarantined_nv_session, Kernel::ResultInvalidState);" in worker.split("Result IGpuWorker::ReleaseMemory",1)[1].split("void IGpuWorker::CreateGpuAccessibleMemory",1)[0]

# Exclusive native worker free performs its final ownership check under NvMap's
# real handle mutex. The stale shared_ptr cannot pin after retirement.
_nvmap_native = (R/"encore-active/eden/src/core/hle/service/nvdrv/core/nvmap.cpp").read_text()
_free_impl = _nvmap_native.split("NvMap::FreeHandleImpl(",1)[1].split("void NvMap::UnmapAllHandles",1)[0]
assert _free_impl.index("std::scoped_lock lock(handle_description->mutex);") < _free_impl.index("handle_description->pins != 0") < _free_impl.index("handle_description->native_retired = true;") < _free_impl.index("--handle_description->dupes")
assert "if (handle_description->native_retired) return 0;" in _nvmap_native
_dupe_owner = _nvmap_native.split("NvResult NvMap::Handle::Duplicate(bool internal_session) {",1)[1].split(
    "\nNvMap::NvMap(",1)[0]
assert _dupe_owner.index("std::scoped_lock lock(mutex);") < _dupe_owner.index(
    "if (!allocated || native_retired ||") < _dupe_owner.index(
    "(dupes <= 0 && internal_dupes <= 0 && pins <= 0)") < _dupe_owner.index(
    "internal_dupes++")
assert "return FreeHandleImpl(handle, internal_session, false);" in _nvmap_native
assert "nvmap.FreeHandleIfUnpinned(id)" in teardown
assert "nvmap.FreeHandleIfUnpinned(region.nvmap_handle)" in worker
assert "nvmap.FreeHandleIfUnpinned(id)" in worker.split("Result IGpuWorker::ReleaseMemory",1)[1].split("void IGpuWorker::CreateGpuAccessibleMemory",1)[0]


# INFLIGHT_NATIVE_AS_LEASE: admitted NS2 work retains an AS health token through
# the GPU queue. Poison/revocation must invalidate the token before command
# fetch/dispatch and before any synthetic completion packet can retire.
dma_h=(R/"encore-active/eden/src/video_core/dma_pusher.h").read_text()
dma_cpp=(R/"encore-active/eden/src/video_core/dma_pusher.cpp").read_text()
assert "CaptureNativeSubmissionLease() const;" in as_h
assert "m_native_submission_lease" in as_h
assert "void nvhost_as_gpu::PoisonNativeAddressSpace() noexcept" in as_cpp
assert as_cpp.count("PoisonNativeAddressSpace();") >= 17
assert "native_sparse_poisoned = true;" not in as_cpp
retire=as_cpp.split("void nvhost_as_gpu::RetireNativeVm(u32 id) {",1)[1].split("\n}",1)[0]
assert 'm_native_submission_lease->store(false, std::memory_order_release)' in retire
submit_impl=nvhost_cpp.split("NvResult nvhost_gpu::SubmitGPFIFOImpl(",1)[1].split("\n}",1)[0]
assert submit_impl.index("CaptureNativeSubmissionLease()") < submit_impl.index("CaptureNativeSyncpointLease(")
assert "list.native_submission_lease = native_submission_lease;" in submit_impl
assert "std::shared_ptr<const std::atomic<bool>> native_submission_lease;" in dma_h
assert 'Native GPFIFO address-space lease retired' in dma_cpp
assert "lease->load(std::memory_order_acquire)" in dma_cpp


# Native H:17 propagation: the already-admitted AS lease is authoritative even
# after process-generation revocation makes IsNative() false. A lease fault is
# latched globally before the exact native channel event is signalled.
registry_h=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/native_gpu_channel_registry.h").read_text()
assert "using FaultNotifier = void (*)(void*) noexcept;" in registry_h
assert "AttachFaultNotifier(" in registry_h and "ReportFault(" in registry_h
assert "it->second.fault_notifier(it->second.fault_context);" in registry_h
step=dma_cpp.split("bool DmaPusher::Step() {",1)[1].split("\n}\n",1)[0]
assert "if (!lease) return;" in step
assert "NativeGpuChannelRegistry::Instance().IsNative(" not in step.split("require_native_submission_lease",1)[1].split("};",1)[0]
fail_native=dma_cpp.split("void DmaPusher::FailNativeSubmission(",1)[1].split("\n}",1)[0]
assert fail_native.index("::Eden::RecordGpuFailure(error);") < fail_native.index(".ReportFault(&channel_state);") < fail_native.index("std::rethrow_exception(error);")
submit_impl=nvhost_cpp.split("NvResult nvhost_gpu::SubmitGPFIFOImpl(",1)[1].split("\n}",1)[0]
assert submit_impl.index("native_channel_registry.Bind(") < submit_impl.index("AttachFaultNotifier(") < submit_impl.index("EnableNativeTiling();") < submit_impl.index("push_gpu_entries(std::move(entries));")
assert "void nvhost_gpu::SignalNativeChannelFault(void* context) noexcept" in nvhost_cpp
assert "native_error_event_mutex" in nvhost_cpp

# Every fatal condition owned by the active DmaPusher must publish through the
# same channel-fault path rather than bypassing H:17 with a direct throw.
for reason in (
    "Native GPFIFO syncpoint wait owner retired",
    "Native GPFIFO syncpoint wait source recycled",
    "Native GPFIFO prefetch resume cursor invalid",
    "Native GPFIFO command unmapped at GPU fetch",
    "Native GPFIFO entry shortened during acquire",
    "Native GPFIFO method on unbound subchannel",
):
    assert f'FailNativeSubmission("{reason}")' in dma_cpp, reason
assert 'throw std::runtime_error("Native GPFIFO' not in dma_cpp

# Puller/Ampere/QMD synchronous GPU failures use the same channel-aware fatal
# path. Direct throws are confined to deferred fence callbacks after
# submission: backing-epoch/alias loss and mirror-publication failure. Each callback
# catches, latches the GPU failure and faults the captured ChannelState.
puller_cpp=(R/"encore-active/eden/src/video_core/engines/puller.cpp").read_text()
for reason in (
    "Native GPFIFO SET_OBJECT class unsupported",
    "Native GPFIFO FENCE_ACTION acquire unsupported",
    "Native GPFIFO syncpoint has no strict renderer fence",
    "Ampere SEM_EXECUTE: unmapped acquire address",
    "Ampere SEM_EXECUTE: parked acquire channel epoch retired",
    "Native Ampere 3D macro channel unavailable",
    "Native Ampere Compute macro channel unavailable",
    "Native inline QMD destination unmapped",
    "Native Compute report semaphore invalid",
    "Native QMD3 dispatch was not executed",
    "Native Ampere Compute multiword payload invalid",
):
    literal=f'"{reason}"'
    pos=puller_cpp.find(literal)
    assert pos >= 0, reason
    # Accept receiver qualification and line wrapping, but require this exact
    # fatal literal to be the argument of the nearby channel-aware helper.
    assert "FailNativeSubmission" in puller_cpp[max(0,pos-96):pos], reason
assert "pusher.FailNativeSubmission(why);" in puller_cpp
assert "pusher.FailNativeSubmission(reason);" in puller_cpp
deferred_throw_reasons = (
    "Ampere SEM_EXECUTE: release backing changed after GPU submit",
    "Ampere SEM_EXECUTE: semaphore mirror publication failed",
    "Native Compute report semaphore backing revoked after GPU submission",
    "Native QMD3 four-word release backing revoked after GPU submission",
    "Native Compute timestamp report backing revoked after GPU submission",
    "Native Compute timestamp report lost CPU alias",
    "Native Compute semaphore mirror publication failed",
    "Native QMD3 release backing revoked after GPU submission",
    "Native QMD3 semaphore mirror publication failed",
)
assert puller_cpp.count("throw std::runtime_error") == len(deferred_throw_reasons)
for reason in deferred_throw_reasons:
    assert reason in puller_cpp
assert puller_cpp.count("Eden::RecordGpuFailure(failure);") >= 4
assert puller_cpp.count(".ReportFault(channel);") >= 4
assert "void FailNativeSubmission(const char* message);" in dma_h

# R457: actual 101 succeeds, then 211 precedes the first usable NVDRV VM.
# Stage only a registered VM with owned backing; replay and commit under
# the same shared mutex; failures never publish a half-initialized FD.
stage = shared_cpp.split("Nvidia::NvResult GpuWorkerSharedState::StageBeforeImport(",1)[1].split("\n}",1)[0]
for marker in ("CanStageBeforeImport(request.address_space)", "NativeNs2GpuVaSmallSplit - request.address",
               "pending_211.lower_bound(key)", "ExactIdentity(identity, request)",
               "pending_211.try_emplace(key, request)", "catch (const std::bad_alloc&)"):
    assert marker in stage, marker
assert bind.index("as->MapNative4K(request.memory") < bind.index("as->CommitNativeVmImport(id)") < bind.index("pending_211.erase(first, completed)")
preimport_rollback=bind.split("bool rollback_safe = !as->IsNativeSparsePoisoned();",1)[1]
assert preimport_rollback.index("as->UnmapNative4K(request.address, request.size)") < preimport_rollback.index("opened_gpu_as.erase(id)")
assert "m_shared->StageBeforeImport(*request)" in _overlay_worker
stage_pos = _overlay_worker.index("m_shared->StageBeforeImport(*request)")
stage_commit = _overlay_worker.index("ledger.CommitPrepared(staged_ledger)", stage_pos)
assert stage_pos < stage_commit < _overlay_worker.index("m_shared->events[request->notification]->Signal(kernel)", stage_commit)
assert "m_shared->CancelBeforeImport(mapping.address_space, mapping.address, mapping.size)" in worker.split("Result IGpuWorker::ReleaseMemory",1)[1].split("void IGpuWorker::CreateGpuAccessibleMemory",1)[0]
assert "m_shared->CancelBeforeImport(mapping.address_space, mapping.address, mapping.size)" in teardown
assert "m_native_vm_retired.store(true, std::memory_order_release)" in native_import
print("NS2_R457_211_PREIMPORT_MAPPING_SOURCE_PASS")

# Compile the production pre-import methods and the real VM slot/worker
# protocol with a narrow GMMU boundary fixture. Exercise replay rather
# than merely checking that a new success branch exists in source.
import os
import shutil
import subprocess
import tempfile
compiler = os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++")
assert compiler, "C++ compiler required for NS2 211 pre-import contract"
identity_decl = shared.split("struct IdentityGpuMapping {", 1)[1].split("\n};", 1)[0]
shared_fields = shared.split("    GpuSessionProtocol::AddressSpaceSlots address_spaces;", 1)[1].split("    void UnbindImportedAddressSpace(", 1)[0]
methods = shared_cpp.split("bool GpuWorkerSharedState::CanStageBeforeImport(", 1)[1].split("GpuWorkerSharedState::~GpuWorkerSharedState()", 1)[0]
fixture = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <tuple>
#include <vector>
#include "core/hle/service/am/service/gpu_worker_protocol.h"
#include "core/hle/service/am/service/gpu_session_protocol.h"
#include "core/hle/service/nvdrv/devices/native_gpu_va_layout.h"
namespace Kernel { struct KProcess {}; }
namespace Service::Nvidia {
enum class NvResult { Success, BadParameter, InvalidState, InsufficientMemory };
namespace Devices {
struct nvhost_as_gpu {
    using Mapping = std::tuple<std::uint32_t,std::uint64_t,std::uint64_t,std::uint8_t,bool>;
    std::map<std::uint64_t, Mapping> mappings;
    Kernel::KProcess* process{};
    std::uint32_t committed{};
    int fail_after{-1};
    bool fail_unmap{};
    bool poison{};
    bool OwnsNativeProcess(Kernel::KProcess* p) { return p == process; }
    bool IsNativeSparsePoisoned() { return poison; }
    NvResult MapNative4K(std::uint32_t handle, std::uint64_t address,
                        std::uint64_t source, std::uint64_t size,
                        std::uint8_t kind, bool cache = false) {
        if (fail_after == 0) return NvResult::InsufficientMemory;
        if (fail_after > 0) --fail_after;
        for (auto& [base, mapping] : mappings) {
            const auto bytes = std::get<2>(mapping);
            assert(base + bytes <= address || address + size <= base);
        }
        assert(mappings.emplace(address, Mapping{handle,source,size,kind,cache}).second);
        return NvResult::Success;
    }
    NvResult UnmapNative4K(std::uint64_t address, std::uint64_t size) {
        if (fail_unmap) { poison = true; return NvResult::InvalidState; }
        auto it = mappings.find(address);
        assert(it != mappings.end() && std::get<2>(it->second) == size);
        mappings.erase(it);
        return NvResult::Success;
    }
    bool CommitNativeVmImport(std::uint32_t id) {
        assert(!committed && !poison);
        committed = id;
        return true;
    }
};
}
}
namespace Service::AM {
struct IdentityGpuMapping {
''' + identity_decl + r'''
};
struct GpuWorkerSharedState {
    std::mutex mutex;
    Kernel::KProcess* native_process{};
    GpuSessionProtocol::AddressSpaceSlots address_spaces;
''' + shared_fields + r'''
    void UnbindImportedAddressSpace(std::uint32_t id, const Nvidia::Devices::nvhost_as_gpu* as);
};
bool GpuWorkerSharedState::CanStageBeforeImport(''' + methods + r'''
}
using namespace Service::AM;
using namespace Service::Nvidia;
using namespace Service::Nvidia::Devices;
namespace GW = Service::AM::GpuWorkerProtocol;
namespace GP = Service::AM::GpuSessionProtocol;
int main() {
    Kernel::KProcess process;
    GpuWorkerSharedState state;
    state.native_process = &process;
    constexpr std::uint64_t identity_va = 0x10000000;
    constexpr std::uint64_t explicit_va = 0x20000000;
    assert(state.address_spaces.Add(11) == GP::Status::Success);
    assert(state.address_spaces.Add(12) == GP::Status::Success);
    assert(state.address_spaces.Add(13) == GP::Status::Success);
    assert(state.address_spaces.Add(14) == GP::Status::Success);
    assert(state.address_spaces.Add(15) == GP::Status::Success);
    assert(state.address_spaces.Add(16) == GP::Status::Success);
    assert(state.address_spaces.Add(17) == GP::Status::Success);
    const GW::Map4K identity{11,7,1,0,identity_va,0x2000,0,0,0,1,0};
    GW::Map4K explicit_map{11,7,1,0,explicit_va,0x1000,0x1000,0,0,0,0};
    assert(state.StageBeforeImport(identity) == NvResult::InvalidState);
    assert(state.address_spaces.Register(11) == GP::Status::Success);
    assert(state.address_spaces.Register(12) == GP::Status::Success);
    assert(state.address_spaces.Register(13) == GP::Status::Success);
    assert(state.address_spaces.Register(14) == GP::Status::Success);
    assert(state.address_spaces.Register(15) == GP::Status::Success);
    assert(state.address_spaces.Register(16) == GP::Status::Success);
    assert(state.address_spaces.Register(17) == GP::Status::Success);
    state.identity_gpu_mappings.push_back({7,identity_va,0x2000});
    assert(state.StageBeforeImport(identity) == NvResult::Success);
    assert(state.StageBeforeImport(explicit_map) == NvResult::Success);
    assert(state.StageBeforeImport(explicit_map) == NvResult::BadParameter);
    auto partial = identity; partial.address += 0x1000; partial.size = 0x1000;
    assert(state.StageBeforeImport(partial) == NvResult::BadParameter);
    auto cross = explicit_map; cross.address_space = 12;
    assert(state.StageBeforeImport(cross) == NvResult::Success);
    auto outside = explicit_map; outside.address = NativeNs2GpuVaSmallSplit;
    assert(state.StageBeforeImport(outside) == NvResult::BadParameter);
    const GW::Modify4K modify{11,0,explicit_va,0x1000,5,3,0};
    assert(state.ModifyBeforeImport(modify));
    assert(!state.CancelBeforeImport(11,explicit_va,0x2000));
    assert(state.CancelBeforeImport(12,explicit_va,0x1000));
    assert(state.StageBeforeImport(cross) == NvResult::Success);
    auto first = std::make_shared<nvhost_as_gpu>(); first->process = &process;
    first->fail_after = 1;
    assert(state.BindImportedAddressSpace(11,first) == NvResult::InsufficientMemory);
    assert(first->mappings.empty() && !first->committed && state.pending_211.size() == 3);
    assert(state.CanStageBeforeImport(11));
    first->fail_after = -1;
    assert(state.BindImportedAddressSpace(11,first) == NvResult::Success);
    assert(first->committed == 11 && first->mappings.size() == 2);
    assert(!state.identity_gpu_mappings[0].HasSpace(11)); // exact explicit owner, no duplicate pin
    assert(std::get<3>(first->mappings.at(explicit_va)) == 3);
    assert(std::get<4>(first->mappings.at(identity_va)));
    assert(state.pending_211.size() == 1 && state.pending_211.begin()->first.first == 12);
    assert(!state.CanStageBeforeImport(11));
    assert(!state.CancelBeforeImport(11,explicit_va,0x1000));
    auto second = std::make_shared<nvhost_as_gpu>(); second->process = &process;
    assert(state.BindImportedAddressSpace(12,second) == NvResult::Success);
    assert(second->mappings.size() == 2 && state.identity_gpu_mappings[0].HasSpace(12));
    assert(state.pending_211.empty());
    // A retired previously imported VM no longer has its explicit 211
    // replay list. Never expose an incomplete replacement address space.
    state.UnbindImportedAddressSpace(12,second.get());
    auto replacement = std::make_shared<nvhost_as_gpu>(); replacement->process = &process;
    assert(state.BindImportedAddressSpace(12,replacement) == NvResult::InvalidState);
    assert(replacement->mappings.empty() && !replacement->committed);
    auto doomed = explicit_map; doomed.address_space = 13;
    assert(state.StageBeforeImport(doomed) == NvResult::Success);
    auto third = std::make_shared<nvhost_as_gpu>(); third->process = &process;
    third->fail_after = 1; third->fail_unmap = true;
    assert(state.BindImportedAddressSpace(13,third) == NvResult::InvalidState);
    assert(!state.CanStageBeforeImport(13) && !state.CancelBeforeImport(13,explicit_va,0x1000));
    assert(state.BindImportedAddressSpace(13,third) == NvResult::InvalidState);
    assert(!third->committed);
    // 213 before any 211 removes only the chosen VM's automatic identity.
    assert(state.SuppressIdentityBeforeImport(state.identity_gpu_mappings[0],14));
    assert(!state.SuppressIdentityBeforeImport(state.identity_gpu_mappings[0],14));
    assert(!state.SuppressIdentityBeforeImport(state.identity_gpu_mappings[0],99));
    auto fourth = std::make_shared<nvhost_as_gpu>(); fourth->process = &process;
    assert(state.BindImportedAddressSpace(14,fourth) == NvResult::Success);
    assert(fourth->mappings.empty());
    // A successful 213 after staging an exact 211 must not resurrect 101.
    auto staged_identity = identity; staged_identity.address_space = 15;
    assert(state.StageBeforeImport(staged_identity) == NvResult::Success);
    assert(!state.UnmapBeforeImport({15,0,identity_va,0x1000,1}));
    assert(state.UnmapBeforeImport({15,0,identity_va,0x2000,1}));
    auto fifth = std::make_shared<nvhost_as_gpu>(); fifth->process = &process;
    assert(state.BindImportedAddressSpace(15,fifth) == NvResult::Success);
    assert(fifth->mappings.empty());
    // A 212 before 211/import modifies only the exact identity in one VM.
    GW::Modify4K identity_modify{16,0,identity_va,0x2000,5,3,1};
    auto& registered_identity = state.identity_gpu_mappings[0];
    assert(state.ModifyIdentityBeforeImport(registered_identity,identity_modify));
    auto partial_modify = identity_modify; partial_modify.size = 0x1000;
    assert(!state.ModifyIdentityBeforeImport(registered_identity,partial_modify));
    auto suppressed_modify = identity_modify; suppressed_modify.address_space = 14;
    assert(!state.ModifyIdentityBeforeImport(registered_identity,suppressed_modify));
    auto sixth = std::make_shared<nvhost_as_gpu>(); sixth->process = &process;
    assert(state.BindImportedAddressSpace(16,sixth) == NvResult::Success);
    assert(std::get<3>(sixth->mappings.at(identity_va)) == 3);
    auto seventh = std::make_shared<nvhost_as_gpu>(); seventh->process = &process;
    assert(state.BindImportedAddressSpace(17,seventh) == NvResult::Success);
    assert(std::get<3>(seventh->mappings.at(identity_va)) == 0);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    cpp=Path(tmp)/"preimport.cpp"
    exe=Path(tmp)/"preimport"
    cpp.write_text(fixture)
    roots=[R/"encore-active/eden/src", R/"encore-active/eden/src",
           R/"sources/eden/src"]
    subprocess.run([compiler,"-std=c++20","-O2","-Wall","-Wextra","-Werror",
                    *[item for root in roots for item in ("-I",str(root))],
                    str(cpp),"-o",str(exe)],check=True,timeout=60)
    subprocess.run([str(exe)],check=True,timeout=15)
print("NS2_R457_211_PREIMPORT_REPLAY_HOST_PASS vm_isolation=1 rollback=1 exact_identity=1")

# The post-import 211 path must adopt exactly one existing 101 owner, rather
# than pinning or allocating the same VA twice. Failed publication restores
# the identity view; unrelated/partial/sparse overlaps still use strict MapNative4K.
promote = native_as_cpp.split("NvResult nvhost_as_gpu::PromoteNativeIdentity4K(",1)[1].split("\n}",1)[0]
for marker in ("mapping_map.find(address)", "allocation_map.find(address)",
               "mapping.handle != handle_id", "mapping.size != size",
               "mapping.sparse_alloc", "owner.mappings.size() != 1",
               "NativeSubmissionAllowed()", "PoisonNativeAddressSpace()",
               "mapping.gpu_cacheable = gpu_cacheable"):
    assert marker in promote, marker
assert "PinHandle(" not in promote and "AllocateFixed(" not in promote
for marker in ("request->memory_offset == 0", "entry.handle == request->memory",
               "entry.address == request->address", "entry.size == request->size",
               "entry.HasSpace(request->address_space)", "if (promote_identity) {",
               "ledger.RecordUnmapped(undo)"):
    assert marker in _overlay_worker, marker
assert _overlay_worker.index("ledger.CommitPrepared(staged_ledger)") < _overlay_worker.index("as->PromoteNativeIdentity4K(") < _overlay_worker.index("identity->RemoveSpace(request->address_space)") < _overlay_worker.index("m_shared->events[request->notification]->Signal(kernel)")
print("NS2_211_POSTIMPORT_IDENTITY_TRANSFER_SOURCE_PASS")

# Kind-preserving 101 adoption does not rewrite the existing GMMU pages.
assert "gmmu->GetPageKind(address + offset) != requested_kind" in promote
assert promote.index("if (kind_changed)") < promote.index("gmmu->Map(address, mapping.ptr")
assert promote.index("gmmu->Map(address, mapping.ptr") < promote.index("mapping.gpu_cacheable = gpu_cacheable")
assert _overlay_worker.index("if (promote_identity) {") < _overlay_worker.index("system.GPU().WaitForIdle();") < _overlay_worker.index("as->PromoteNativeIdentity4K(")
print("NS2_211_IDENTITY_KIND_PRESERVATION_SOURCE_PASS")

# A 213 can remove an implicit 101 mapping with no 211 ledger entry.
identity_unmap = worker.split("void IGpuWorker::NormalUnmapGpuMemory4K(",1)[1].split("\n}",1)[0]
for marker in ("entry.address == request->address", "entry.size == request->size",
               "identity->HasSpace(request->address_space)", "m_shared->SuppressIdentityBeforeImport(",
               "identity->RemoveSpace(request->address_space)", "m_shared->UnmapBeforeImport(*request)"):
    assert marker in identity_unmap, marker
assert "if (identity.IsSuppressed(id)) continue;" in bind
print("NS2_213_IDENTITY_UNMAP_SOURCE_PASS")

# Native NS2 SET_OBJECT(0) is an unbind, not an unsupported-class fault.
# Revoke the previous 3D/compute ticket and invalidate the pusher subchannel;
# retain fatal admission for genuinely unknown nonzero native classes.
set_object = native_puller.split("void Puller::ProcessBindMethod(", 1)[1].split(
    "void Puller::ProcessFenceActionMethod(", 1)[0]
zero_unbind = set_object.split("    if (engine == 0 && ", 1)[1].split("#endif", 1)[0]
assert "IsNative(&dma_pusher.channel_state)" in zero_unbind
assert "dma_pusher.BindSubchannel(nullptr, method_call.subchannel, EngineTypes::Nv01Timer);" in zero_unbind
assert "return;" in zero_unbind
assert set_object.index("    retire_native_3d();\n    retire_native_compute();") < (
    set_object.index("    if (engine == 0 && ")) < set_object.index("    switch (engine_id) {")
assert "dma_pusher.FailNativeSubmission(\"Native GPFIFO SET_OBJECT class unsupported\");" in set_object
print("NS2_GPU_CLASS_ZERO_NATIVE_UNBIND_OWNER_PASS")

# Identity 212 uses the same verified ownership as 213, with per-VM replay.
identity_modify = worker.split("void IGpuWorker::NormalModifyGpuMemory4K(",1)[1].split("\n}",1)[0]
for marker in ("!m_quarantined_nv_session", "entry.address == request->address",
               "entry.size == request->size", "identity->HasSpace(request->address_space)",
               "as->ModifyNativeKind(", "m_shared->ModifyIdentityBeforeImport(*identity, *request)"):
    assert marker in identity_modify, marker
assert "identity.KindFor(id)" in bind
print("NS2_212_IDENTITY_KIND_SOURCE_PASS")

# 26/11 NS2 GSV 435/1510/429 image-layout compatibility with working
# Lichii/Eglantine owners. Test the production header on host; this proves
# only layout/count and backing-ledger contracts, never console first frame.
image_layout = (R / "encore-active/eden/src/core/hle/service/am/service/native_image_layout.h")
layout_source = image_layout.read_text()
gsv_source = (R / "encore-active/eden/src/core/hle/service/am/service/graphics_supervisor.cpp").read_text()
assert "preference[6] != 1 && preference[6] != 4 && preference[6] != 5" in layout_source
assert "const u64 bytes_per_pixel = preference[6] == 5 ? 8 : 4;" in layout_source
assert "const u64 requested_images = std::max<u64>(count, 1);" in layout_source
assert "CalculateNativeImageSizingRequirements" in layout_source
assert "ParseNativeImageSizingRequest" in gsv_source
assert gsv_source.count("CalculateNativeImageSizingRequirements(") == 1
strict_create = gsv_source.split("void IGraphicsSupervisor::CreateNativeImage(",1)[1].split(
    "void IGraphicsSupervisor::ConfigureNativeWindowImagePool",1)[0]
assert "CalculateNativeImageRequirements(preferences, count)" in strict_create
assert "CalculateNativeImageSizingRequirements" not in strict_create
assert "const u32 count = std::max<u32>(packet[18], 1);" in gsv_source
assert "if (live && live->size >= requirements->size)" in gsv_source
assert "handle->SnapshotNativeRange(0, 0)" in gsv_source
create_image = gsv_source.split("void IGraphicsSupervisor::CreateNativeImage(",1)[1].split(
    "void IGraphicsSupervisor::ConfigureNativeWindowImagePool(",1)[0]
assert create_image.index("SnapshotNativeRange(0, 0)") < create_image.index(
    "handle->Duplicate(true)") < create_image.index("m_native_images.Create(")
assert "handle->allocated" not in create_image and "handle->size" not in create_image
# The same backing contract applies to the actual NS2 codec/chat video
# image-pool producer. No unlocked handle extent/session reads are allowed
# between layout validation and the retained duplicate/pin.
video_pool = gsv_source.split("void IGraphicsSupervisor::CreateVideoImagePool(",1)[1].split(
    "void IGraphicsSupervisor::DestroyVideoImagePool(",1)[0]
assert "handle->SnapshotNativeRange(0, 0)" in video_pool
assert "live->size >= layout->total_bytes" in video_pool
assert "GetSession(live->session_id)" in video_pool
assert "count, backing, live->size," in video_pool
assert video_pool.index("SnapshotNativeRange(0, 0)") < video_pool.index(
    "handle->Duplicate(true)") < video_pool.index("nvmap.PinHandle(backing, false)")
assert "handle->allocated" not in video_pool and "handle->size" not in video_pool
# The real video decoder's lookup/write side must consume the same pinned
# backing that 911/1211 published, under NvMap's handle mutex rather than
# racing FreeHandle/UnpinHandle during a guest write or GPU invalidation.
for name, end in (("LookupVideoSurface", "WriteVideoSurface"),
                  ("WriteVideoSurface", "// 901 is")):
    segment = gsv_source.split(f"IGraphicsSupervisor::{name}(",1)[1].split(end,1)[0]
    assert "const std::scoped_lock lock{m_native_memory_mutex};" in segment
    assert "const std::scoped_lock handle_lock{handle->mutex};" in segment
    assert "handle->internal_dupes <= 0 || handle->pins <= 0" in segment
    assert "handle->native_retired" in segment
    assert "handle->size < record->size" in segment
    assert "session_id = handle->session_id;" in segment
    assert segment.index("handle_lock{handle->mutex}") < segment.index(
        "session_id = handle->session_id;") < segment.index(
        "container.GetSession(session_id)")
write_surface = gsv_source.split("IGraphicsSupervisor::WriteVideoSurface(",1)[1].split(
    "// 901 is",1)[0]
assert "device_address = handle->d_address;" in write_surface
assert "InvalidateRegion(device_address + view->offset, pixels.size())" in write_surface
assert write_surface.index("GetMemory().WriteBlock(") < write_surface.index(
    "InvalidateRegion(device_address + view->offset, pixels.size())")
assert "InvalidateRegion(handle->d_address" not in write_surface
assert "if (result.IsError())" in gsv_source
import shutil
import subprocess
import tempfile
import os
cpp = r"""
#include <array>
#include <cassert>
#include "core/hle/service/am/service/native_image_layout.h"
using Service::AM::CalculateNativeImageRequirements;
using Service::AM::CalculateNativeImageSizingRequirements;
using Service::AM::NativeImageLedger;
int main() {
    std::array<u32,16> pref{};
    pref[1]=2;
    pref[2]=((1080u-1)<<16)|(1920u-1);
    pref[4]=7;
    pref[5]=120;
    pref[6]=1;
    pref[7]=1;
    const auto rgba = CalculateNativeImageRequirements(pref,1);
    assert(rgba && rgba->size==120ull*64*1152 && rgba->alignment==4096);
    const auto zero = CalculateNativeImageRequirements(pref,0);
    assert(zero && zero->size==rgba->size && zero->alignment==rgba->alignment);
    const auto pair = CalculateNativeImageRequirements(pref,2);
    assert(pair && pair->size==rgba->size*2);
    pref[6]=4;
    const auto rgb10 = CalculateNativeImageRequirements(pref,1);
    assert(rgb10 && rgb10->size==rgba->size);
    pref[6]=5;
    assert(!CalculateNativeImageRequirements(pref,1)); // 4-byte pitch is too short
    pref[5]=240;
    const auto fp16 = CalculateNativeImageRequirements(pref,1);
    assert(fp16 && fp16->size==rgba->size*2 && fp16->alignment==4096);
    const auto fp16_zero = CalculateNativeImageRequirements(pref,0);
    assert(fp16_zero && fp16_zero->size==fp16->size);
    NativeImageLedger ledger;
    assert(!ledger.Create(11, fp16->size-1,*fp16,pref,1,1));
    const auto id=ledger.Create(11,fp16->size,*fp16,pref,1,1);
    assert(id && *id==1 && ledger.Get(*id)->offset==0);
    // Publication remains fail-closed for an unreviewed format.
    // Reset to the original RGBA8 geometry first; the previous FP16 case
    // deliberately doubled the raw pitch.
    pref[4]=7; pref[5]=120; pref[6]=99;
    assert(!CalculateNativeImageRequirements(pref,1));
    const auto unknown_size = CalculateNativeImageSizingRequirements(pref,1);
    assert(unknown_size && unknown_size->size==rgba->size &&
           unknown_size->alignment==8192);

    // Broken raw block geometry gets a bounded 64-byte pitch / 128-row
    // sizing fallback instead of a zero NativeWindow requirement.
    pref[6]=1; pref[4]=0; pref[5]=0;
    assert(!CalculateNativeImageRequirements(pref,1));
    const auto fallback = CalculateNativeImageSizingRequirements(pref,1);
    assert(fallback && fallback->size==120ull*64*1152 &&
           fallback->alignment==8192);

    // The same sizing tolerance never authorizes 429 publication.
    pref[6]=5; pref[5]=0;
    assert(!CalculateNativeImageRequirements(pref,1));
    assert(CalculateNativeImageSizingRequirements(pref,1));
}
"""
compilers = list(dict.fromkeys(x for x in (shutil.which("clang++"),shutil.which("g++")) if x))
assert compilers
with tempfile.TemporaryDirectory(prefix="eden-ns2-gsv-image-layout-") as tmp:
    source = __import__("pathlib").Path(tmp) / "native_image.cpp"
    source.write_text(cpp)
    for cc in compilers:
        for opt in ("-O0", "-O2"):
            executable = source.with_name("native_image_" + __import__("pathlib").Path(cc).name.replace("+","p") + opt)
            built = subprocess.run([cc,"-std=c++20",opt,"-Wall","-Wextra","-Werror",
                                    "-fsanitize=undefined","-fno-sanitize-recover=all",
                                    "-I"+str(R/"encore-active/eden/src"),
                                    "-I"+str(R/"sources/eden/src"),
                                    str(source),"-o",str(executable)],
                                   capture_output=True,text=True,timeout=60,env=os.environ.copy())
            assert built.returncode==0,(cc,built.stderr[-3500:])
            output = subprocess.run([str(executable)],capture_output=True,text=True,timeout=15)
            assert output.returncode==0,(cc,output.stderr[-3500:])
print("NS2_GSV_NATIVE_IMAGE_LAYOUT_REAL_OWNER_HOST_PASS zero_count=one RGBA8=4 RGBA16F=8 backing=bounded")
# Reuse the compiled production HasPendingGpuSemaphoreRelease body, not a
# handwritten approximation. A pending GPU release is associated with its
# physical backing word: two GPU virtual pages aliasing that word BOTH observe
# the in-flight producer (as in upstream Lichii's physical-word GPU write
# check). Exact (GPU page, backing word) ownership still governs Begin/End,
# and completed-value provenance remains page-exact. Unknown process epochs,
# different backing words and fully retired producers must fail closed.
src_method = native_process_registry.split(
    "    [[nodiscard]] bool HasPendingGpuSemaphoreRelease(", 1)[1].split(
        "\n    // True only while", 1)[0]
src_method = "    [[nodiscard]] bool HasPendingGpuSemaphoreRelease(" + src_method
assert "const auto word = device_address & ~std::uint64_t{3};" in src_method
assert "published.device_address == word && published.pending_releases != 0" in src_method
assert "published.gpu_page == page" not in src_method
# Exact registration and retirement are deliberately NOT widened by this
# advisory query. A different physical word or process must never borrow them.
producer_begin = native_process_registry.split(
    "[[nodiscard]] bool BeginGpuSemaphoreRelease(", 1)[1].split(
        "\n    void EndGpuSemaphoreRelease(", 1)[0]
producer_end = native_process_registry.split(
    "void EndGpuSemaphoreRelease(", 1)[1].split(
        "\n    [[nodiscard]] bool HasPendingGpuSemaphoreRelease(", 1)[0]
producer_value = native_process_registry.split(
    "void RecordGpuSemaphoreValue(", 1)[1].split(
        "\n    // Register a backend GPU producer", 1)[0]
for exact_owner in (producer_begin, producer_end, producer_value):
    assert "published.device_address == word &&" in exact_owner
    assert "published.gpu_page == page" in exact_owner
producer_fixture = r"""
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>
namespace Kernel { struct KProcess {}; }
struct Ticket { Kernel::KProcess* process{}; std::uint64_t generation{}; };
struct GpuSemaphoreValue {
    std::uint64_t device_address{}, gpu_page{};
    std::uint32_t value{};
    bool valid{};
    std::uint32_t pending_releases{};
};
struct Owner {
    std::uint64_t generation{};
    std::size_t gpu_semaphore_value_count{};
    std::array<GpuSemaphoreValue,4> gpu_semaphore_values{};
};
class NativeGpuProcessRegistry {
public:
    mutable std::mutex mutex;
    std::unordered_map<Kernel::KProcess*,Owner> owners;
__ACTUAL_PRODUCER_METHOD__
};
int main() {
    Kernel::KProcess p;
    NativeGpuProcessRegistry registry;
    auto& owner = registry.owners[&p];
    owner.generation=7;
    owner.gpu_semaphore_value_count=3;
    // Two virtual pages alias one physical word; a third is unrelated.
    owner.gpu_semaphore_values[0] = {0x1000,0x4000,0,false,1};
    owner.gpu_semaphore_values[1] = {0x1000,0x7000,0,false,0};
    owner.gpu_semaphore_values[2] = {0x2000,0x9000,0,false,0};
    Ticket current{&p,7};
    assert(registry.HasPendingGpuSemaphoreRelease(current,0x4004,0x1000));
    assert(registry.HasPendingGpuSemaphoreRelease(current,0x7004,0x1000));
    assert(registry.HasPendingGpuSemaphoreRelease(current,0x8004,0x1000));
    assert(!registry.HasPendingGpuSemaphoreRelease(current,0x7004,0x2000));
    assert(!registry.HasPendingGpuSemaphoreRelease(current,0x7004,0x3000));
    assert(!registry.HasPendingGpuSemaphoreRelease({&p,8},0x7004,0x1000));
    assert(!registry.HasPendingGpuSemaphoreRelease({nullptr,7},0x7004,0x1000));
    Kernel::KProcess unrelated;
    registry.owners[&unrelated].generation=7;
    assert(!registry.HasPendingGpuSemaphoreRelease({&unrelated,7},0x7004,0x1000));
    owner.gpu_semaphore_values[1].pending_releases=1;
    owner.gpu_semaphore_values[0].pending_releases=0;
    assert(registry.HasPendingGpuSemaphoreRelease(current,0x4004,0x1000));
    assert(registry.HasPendingGpuSemaphoreRelease(current,0x7004,0x1000));
    // Once BOTH aliases have retired, no false pending producer remains.
    owner.gpu_semaphore_values[1].pending_releases=0;
    assert(!registry.HasPendingGpuSemaphoreRelease(current,0x4004,0x1000));
    assert(!registry.HasPendingGpuSemaphoreRelease(current,0x7004,0x1000));
    owner.gpu_semaphore_values[2].pending_releases=1;
    assert(registry.HasPendingGpuSemaphoreRelease(current,0x4004,0x2000));
    assert(!registry.HasPendingGpuSemaphoreRelease(current,0x4004,0x1000));
    assert(!registry.HasPendingGpuSemaphoreRelease(current,0x4004,0x3000));
}
""".replace("__ACTUAL_PRODUCER_METHOD__",src_method)
with tempfile.TemporaryDirectory(prefix="encore-ns2-sem-page-owner-") as tmp:
    source=Path(tmp)/"page_owner.cpp"
    source.write_text(producer_fixture)
    cc=shutil.which("clang++") or shutil.which("g++")
    assert cc
    for opt in ("-O0","-O2"):
        binary=Path(tmp)/("page_owner_"+opt)
        built=subprocess.run([cc,"-std=c++20",opt,"-Wall","-Wextra","-Werror",
            "-fsanitize=undefined","-fno-sanitize-recover=all",
            str(source),"-o",str(binary)],capture_output=True,text=True,timeout=60)
        assert built.returncode==0,(opt,built.stderr[-3500:])
        executed=subprocess.run([str(binary)],capture_output=True,text=True,timeout=15)
        assert executed.returncode==0,(opt,executed.stderr[-3500:])
print("NS2_GPU_SEMAPHORE_PRODUCER_ALIAS_HOST_PASS compiled_owner=1 physical_alias=1 exact_retirement=1 epoch=1 word_isolation=1")


# Compile the actual selected NvMap::UnmapAllHandles implementation in a
# small owner harness. A guest FromId duplication must be fully retired on
# last-session close; a different session and internal owner must survive.
# Replacing the method with the old one-FreeHandle-per-ID implementation
# makes the duplicate-count assertions fail.
import os
import subprocess
import tempfile

nvmap_owner = (R / "encore-active/eden/src/core/hle/service/nvdrv/core/nvmap.cpp").read_text()
nvmap_cleanup_prefix = "std::vector<std::shared_ptr<NvMap::Handle>> NvMap::UnmapAllHandles("
nvmap_cleanup = nvmap_cleanup_prefix + nvmap_owner.split(
    nvmap_cleanup_prefix, 1)[1].split(
    "\n\n} // namespace Service::Nvidia::NvCore", 1)[0]
assert "guest_references = handle->dupes;" in nvmap_cleanup
assert "if (!FreeHandle(id, false))" in nvmap_cleanup
assert "UnlockHandleMemory(" not in nvmap_cleanup
assert "handle_description->device_share_owner.SetObject(process);" in (
    R / "encore-active/eden/src/core/hle/service/nvdrv/devices/nvmap.cpp").read_text()
assert "NvMap::Handle::~Handle()" in nvmap_owner
close_harness = r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>
using s32 = std::int32_t;
using u64 = std::uint64_t;
namespace Service::Nvidia::NvCore {
struct SessionId { std::size_t id; };
struct NvMap {
    struct Handle {
        std::mutex mutex;
        SessionId session_id{};
        s32 dupes{};
        s32 internal_dupes{};
        s32 pins{};
        bool native_retired{}, device_locked{};
        u64 address{0x2000}, size{0x1000};
    };
    struct FreeInfo {
        u64 address{}, size{};
        bool was_uncached{}, was_device_locked{}, can_unlock{};
    };
    std::map<int, std::shared_ptr<Handle>> handles;
    std::mutex handles_lock;
    std::map<int, int> releases;
    std::map<std::size_t, int> unlocks;
    void UnlockHandleMemory(std::size_t sid, const FreeInfo& info) {
        assert(info.was_device_locked && info.can_unlock && info.address);
        ++unlocks[sid];
    }
    std::optional<int> FreeHandle(int id, bool internal) {
        std::shared_ptr<Handle> handle;
        {
            std::scoped_lock lk{handles_lock};
            const auto it = handles.find(id);
            if (it == handles.end()) return {};
            handle = it->second;
        }
        std::scoped_lock lk{handle->mutex};
        if (internal || handle->native_retired || handle->dupes <= 0) return {};
        --handle->dupes;
        ++releases[id];
        if (handle->dupes == 0 && handle->internal_dupes == 0) {
            std::scoped_lock map_lock{handles_lock};
            handles.erase(id);
        }
        return 1;
    }
    std::vector<std::shared_ptr<Handle>> UnmapAllHandles(SessionId session_id);
};
/* SELECTED_NVMAP_CLEANUP */
} // namespace Service::Nvidia::NvCore
int main() {
    using namespace Service::Nvidia::NvCore;
    NvMap nvmap;
    const auto add = [&](int id, int session, s32 dupes,
                         s32 internal = 0, bool retired = false,
                         bool locked = false) {
        auto handle = std::make_shared<NvMap::Handle>();
        handle->session_id = {static_cast<std::size_t>(session)};
        handle->dupes = dupes;
        handle->internal_dupes = internal;
        handle->native_retired = retired;
        handle->device_locked = locked;
        nvmap.handles.emplace(id, std::move(handle));
    };
    add(4, 1, 1, 0, false, true);
    add(8, 1, 3, 0, false, true);  // FromId twice, still ONE lock
    add(12, 2, 2, 0, false, true); // unrelated session must remain locked
    add(16, 1, 4, 1, false, true); // compositor duplicate retains lock
    add(20, 1, 1, 0, true); // native-retired handle is not released again
    add(24, 1, 1); // native GPU-only alias was NEVER device-locked
    const auto released = nvmap.UnmapAllHandles({1});
    assert(released.size() == 4);
    assert(!nvmap.handles.contains(4) && !nvmap.handles.contains(8));
    assert(nvmap.handles.contains(12));
    assert(nvmap.handles.contains(16));
    assert(nvmap.handles.at(16)->dupes == 0);
    assert(nvmap.handles.at(16)->internal_dupes == 1);
    assert(nvmap.handles.contains(20));
    assert(nvmap.releases[8] == 3 && nvmap.releases[16] == 4);
    assert(nvmap.handles.at(16)->device_locked);
    assert(!nvmap.handles.contains(24) && nvmap.unlocks[1] == 0);
    const auto released_foreign = nvmap.UnmapAllHandles({2});
    assert(released_foreign.size() == 1);
    assert(!nvmap.handles.contains(12));
    assert(nvmap.releases[12] == 2);
    assert(nvmap.unlocks[2] == 0 && nvmap.unlocks[1] == 0);
}
""".replace("/* SELECTED_NVMAP_CLEANUP */", nvmap_cleanup)
with tempfile.TemporaryDirectory(prefix="encore-nvmap-session-") as tmp:
    source = os.path.join(tmp, "close.cpp")
    binary = os.path.join(tmp, "close")
    with open(source, "w") as file:
        file.write(close_harness)
    subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++20",
                    "-Wall", "-Wextra", "-Werror", "-O1",
                    "-fsanitize=address,undefined", source, "-o", binary],
                   check=True, timeout=60)
    subprocess.run([binary], check=True, timeout=20)
print("NS2_NVMAP_SESSION_CLOSE_DUPLICATES_HOST_PASS guest_refs=all foreign=preserved internal=preserved no_premature_unlock=1")


# Reuse the selected native-AS source itself for GSV-102 raw-alias ownership.
# The actual GMMU/PTE + NvMap unpin logic remains FreeMappingLocked.
import shutil as _sh102
from pathlib import Path as _P102
_as102=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_as_gpu.cpp").read_text()
_wr102=(R/"encore-active/eden/src/core/hle/service/am/service/gpu_worker.cpp").read_text()
_start102="bool nvhost_as_gpu::HasNativeMappingsOfHandle(u32 handle_id) {"
_end102="NvResult nvhost_as_gpu::UnmapNative4K(u64 address, u64 size) {"
assert _as102.count(_start102)==1 and _as102.count(_end102)==1
_owner102=_start102+_as102.split(_start102,1)[1].split(_end102,1)[0]
_release102=_wr102.split("Result IGpuWorker::ReleaseMemory(",1)[1].split("\nvoid IGpuWorker::CreateGpuAccessibleMemory(",1)[0]
assert _release102.index("HasNativeMappingsOfHandle(id)") < _release102.index(
    "TryRetireNativeMappings()") < _release102.index(
    "RetireNativeHandleMappingsAfterFence(id)") < _release102.index("handle->pins == 0")
assert "if (!FreeMappingLocked(address)) return NvResult::InvalidState;" in _owner102
_fixture102=r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <new>
#include <ranges>
#include <vector>
using u32=std::uint32_t; using u64=std::uint64_t;
enum class NvResult {Success,BadParameter,InsufficientMemory,InvalidState};
struct Mapping {u32 handle;u64 size;bool fixed;};
struct Allocation {std::vector<u64> mappings;u64 size;};
namespace NativeGpuAllocation {
template<class T> auto FindContaining(T& values,u64 address,u64 size) {
 auto it=values.upper_bound(address);
 if(it==values.begin()) return values.end();
 --it;
 return address>=it->first && address-it->first<it->second.size &&
   size<=it->second.size-(address-it->first) ? it:values.end();
}}
struct nvhost_as_gpu {
 std::mutex mutex; std::map<u64,Mapping> mapping_map;
 std::map<u64,Allocation> allocation_map; int m_native_process{1};
 struct {bool initialised{true};} vm;
 bool native_sparse_poisoned{}; bool epoch{true}; u64 fail_at{~u64{}};
 std::vector<u64> retired;
 bool NativeEpochCurrent() const {return epoch;}
 bool FreeMappingLocked(u64 address) noexcept {
   if(address==fail_at) return false;
   retired.push_back(address);
   return mapping_map.erase(address)==1;
 }
 bool HasNativeMappingsOfHandle(u32);
 NvResult RetireNativeHandleMappingsAfterFence(u32);
};
__METHODS__
int main() {
 nvhost_as_gpu as;
 as.mapping_map.emplace(0x1000,Mapping{7,0x1000,true});
 as.mapping_map.emplace(0x3000,Mapping{7,0x1000,false});
 as.mapping_map.emplace(0x5000,Mapping{9,0x1000,true});
 as.allocation_map.emplace(0x1000,Allocation{{0x1000},0x1000});
 as.allocation_map.emplace(0x5000,Allocation{{0x5000},0x1000});
 assert(as.HasNativeMappingsOfHandle(7) && !as.HasNativeMappingsOfHandle(8));
 assert(as.RetireNativeHandleMappingsAfterFence(7)==NvResult::Success);
 assert(as.retired.size()==2 && as.mapping_map.size()==1);
 assert(as.mapping_map.contains(0x5000) && as.allocation_map.at(0x1000).mappings.empty());
 assert(as.allocation_map.at(0x5000).mappings.size()==1);
 assert(as.RetireNativeHandleMappingsAfterFence(7)==NvResult::Success);
 assert(as.RetireNativeHandleMappingsAfterFence(0)==NvResult::BadParameter);
 as.mapping_map.emplace(0x7000,Mapping{7,0x1000,true});
 as.fail_at=0x7000;
 assert(as.RetireNativeHandleMappingsAfterFence(7)==NvResult::InvalidState);
 assert(as.mapping_map.contains(0x7000));
 as.fail_at=~u64{}; as.epoch=false;
 assert(as.RetireNativeHandleMappingsAfterFence(7)==NvResult::InvalidState);
 assert(as.mapping_map.contains(0x7000));
 std::puts("NS2_GPU102_NATIVE_ALIAS_SELECTED_CPP_PASS");
}
""".replace("__METHODS__",_owner102)
with tempfile.TemporaryDirectory(prefix="encore-102-native-alias-") as directory:
    src=_P102(directory)/"alias.cpp";src.write_text(_fixture102)
    n=0
    for compiler in ("g++","clang++"):
        if not _sh102.which(compiler):continue
        output=_P102(directory)/("alias-"+compiler.replace("+","p"))
        proc=subprocess.run([compiler,"-std=c++20","-O1","-Wall","-Wextra","-Werror",
                             str(src),"-o",str(output)],capture_output=True,text=True,timeout=60)
        assert proc.returncode==0,(compiler,proc.stderr[-4000:])
        executed=subprocess.run([str(output)],capture_output=True,text=True,timeout=15)
        assert executed.returncode==0,(compiler,executed.stderr[-3000:])
        assert "NS2_GPU102_NATIVE_ALIAS_SELECTED_CPP_PASS" in executed.stdout
        n+=1
    assert n>0
print("NS2_GPU102_NATIVE_ALIAS_HOST_PASS compilers=",n,"PS5_GAMEPLAY=NOT_TESTED")


# Real CallPullerMethod dispatch: DKB/Pokopia 17/12 now reach a rejected
# native host method. C76F SEM_ADDR_LO/HI and SEM_PAYLOAD_LO are state writes,
# NOT operations. Test the actual selected method, including all four
# semaphore words and the subsequent 0x1b execution/NS1 separation.
# NVIDIA/open-gpu-doc classes/host/clc76f.h blob a88e9c1b.
from pathlib import Path as _PullerPath
import shutil as _puller_shutil
import subprocess as _puller_subprocess
import tempfile as _puller_tempfile
_puller_begin = "void Puller::CallPullerMethod(DmaPusher& dma_pusher, const MethodCall& method_call) {"
_puller_end = "\n// Research-only native Ampere 3D MME."
assert puller.count(_puller_begin) == 1 and puller.count(_puller_end) == 1
_puller_method = _puller_begin + puller.split(_puller_begin,1)[1].split(_puller_end,1)[0]
_puller_enum = "enum class BufferMethods : u32 {" + dma_header.split("enum class BufferMethods : u32 {",1)[1].split("};",1)[0] + "};"
_puller_fixture = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
using u32 = std::uint32_t;
#define LOG_ERROR(...) do {} while (0)
struct Channel { bool native{}; };
namespace Service::Nvidia::Devices {
struct NativeGpuChannelRegistry {
    static NativeGpuChannelRegistry& Instance() { static NativeGpuChannelRegistry r; return r; }
    bool IsNative(const Channel* channel) const { return channel->native; }
};
}
struct Rasterizer {
    unsigned references{}, idle{}, invalidations{}, fences{};
    void SignalReference() { ++references; }
    void WaitForIdle() { ++idle; }
    void InvalidateGPUCache() { ++invalidations; }
    void ReleaseFences() { ++fences; }
};
struct DmaPusher {
    Channel channel_state{};
    Rasterizer rasterizer_object{};
    Rasterizer* rasterizer{&rasterizer_object};
    [[noreturn]] void FailNativeSubmission(const char* reason) { throw std::runtime_error(reason); }
};
__ENUM__
struct Puller {
    struct MethodCall {u32 method, argument, subchannel;};
    struct {std::array<u32,64> reg_array{};} regs;
    unsigned native_exec{}, legacy_acquire{}, legacy_release{}, binds{}, fence{}, trigger{};
    std::array<u32,4> consumed{};
    u32 control{};
    bool legacy_trigger{};
    void ProcessBindMethod(DmaPusher&, const MethodCall&) { ++binds; }
    void ProcessFenceActionMethod(DmaPusher&) { ++fence; }
    void ProcessSemaphoreTriggerMethod(DmaPusher&) { ++trigger; }
    void ProcessSemaphoreAcquire(DmaPusher&) { ++legacy_acquire; }
    void ProcessSemaphoreRelease(DmaPusher&) { ++legacy_release; }
    void ProcessNativeSemaphoreExecute(DmaPusher&,u32 v,bool legacy=false) {
        ++native_exec; control=v; legacy_trigger=legacy;
        for (u32 n=0;n<4;++n) consumed[n]=regs.reg_array[(legacy ? 4 : 0x17)+n];
    }
    void CallPullerMethod(DmaPusher&,const MethodCall&);
};
__METHOD__
int main() {
    Puller p; DmaPusher d; d.channel_state.native=true;
    for (u32 n=0;n<4;++n) {
        p.CallPullerMethod(d,{0x17+n,0x100+n,2});
        assert(p.regs.reg_array[0x17+n]==0x100+n);
        assert(p.native_exec==0 && p.legacy_acquire==0 && p.legacy_release==0);
    }
    p.CallPullerMethod(d,{0x1b,1,2});
    assert(p.native_exec==1 && p.control==1);
    for (u32 n=0;n<4;++n) assert(p.consumed[n]==0x100+n);
    assert(!p.legacy_trigger);
    p.CallPullerMethod(d,{4,0x12,6});
    p.CallPullerMethod(d,{5,0x3450,6});
    p.CallPullerMethod(d,{6,0x789,6});
    p.CallPullerMethod(d,{7,0x1000002,6});
    assert(p.native_exec==2 && p.legacy_trigger && p.control==0x1000002);
    assert(p.consumed[0]==0x12 && p.consumed[1]==0x3450 &&
           p.consumed[2]==0x789 && p.consumed[3]==0x1000002);
    for (u32 n=0;n<4;++n) assert(p.regs.reg_array[0x17+n]==0x100+n);
    for (u32 method: {0x1u,0x8u,0x16u,0x1fu,0x20u,0x21u}) {
        bool rejected=false;
        try { p.CallPullerMethod(d,{method,0,2}); }
        catch(const std::runtime_error& e) {
            char expected[112]{};
            std::snprintf(expected,sizeof(expected),"Native GPFIFO puller method unsupported: method=0x%x sub=2",method);
            rejected=std::string(e.what())==expected;
        }
        assert(rejected);
    }
    assert(p.native_exec==2 && p.trigger==0);
    // C76F MEM_OP_A/C only store controls; MEM_OP_D executes the selected
    // operation. Every documented L2/TLB operation is one host cache flush
    // plus one fence retirement; unknown operations stay refused.
    p.CallPullerMethod(d,{0xa,0x1234,2});
    p.CallPullerMethod(d,{0xc,0x5678,2});
    assert(d.rasterizer_object.invalidations==0 && d.rasterizer_object.fences==0);
    for (u32 op: {0x05u,0x09u,0x0au,0x0bu,0x0du,0x0eu,0x0fu,0x10u,0x15u,0x16u}) {
        const unsigned inv=d.rasterizer_object.invalidations, fen=d.rasterizer_object.fences;
        p.CallPullerMethod(d,{0xd,op<<27,2});
        assert(d.rasterizer_object.invalidations==inv+1 && d.rasterizer_object.fences==fen+1);
    }
    {
        bool rejected=false;
        try { p.CallPullerMethod(d,{0xd,0x1bu<<27,2}); }
        catch(const std::runtime_error& e) {
            rejected=std::string(e.what()).find("arg=0xd8000000")!=std::string::npos;
        }
        assert(rejected);
        assert(d.rasterizer_object.invalidations==10 && d.rasterizer_object.fences==10);
    }
    d.channel_state.native=false;
    for (u32 n=0;n<3;++n) p.CallPullerMethod(d,{0x17+n,0x200+n,2});
    p.CallPullerMethod(d,{0x1a,0x555,2});
    p.CallPullerMethod(d,{0x1b,0x666,2});
    assert(p.native_exec==2 && p.legacy_acquire==1 && p.legacy_release==1);
    p.CallPullerMethod(d,{0x7,0,2});
    assert(p.trigger==1);
    std::puts("NS2_NATIVE_SEMAPHORE_HOST_DISPATCH_CPP_PASS");
}
""".replace("__ENUM__",_puller_enum).replace("__METHOD__",_puller_method)
with _puller_tempfile.TemporaryDirectory(prefix="encore-native-sem-host-dispatch-") as directory:
    src=_PullerPath(directory)/"puller.cpp"; src.write_text(_puller_fixture)
    n=0
    for compiler in ("g++","clang++"):
        if not _puller_shutil.which(compiler): continue
        for platform in ("linux", "ps5"):
            out=_PullerPath(directory)/(compiler.replace("+","p")+"-"+platform)
            defines=["-DPS5_NATIVE=1"] if platform=="ps5" else []
            proc=_puller_subprocess.run([compiler,"-std=c++20","-O1","-Wall","-Wextra","-Werror",
                "-fsanitize=undefined","-fno-sanitize-recover=all",*defines,str(src),"-o",str(out)],
                capture_output=True,text=True,timeout=60)
            assert proc.returncode==0,(compiler,platform,proc.stderr[-4000:])
            executed=_puller_subprocess.run([str(out)],capture_output=True,text=True,timeout=10)
            assert executed.returncode==0,(compiler,platform,executed.stderr[-4000:])
            assert "NS2_NATIVE_SEMAPHORE_HOST_DISPATCH_CPP_PASS" in executed.stdout
            print("NS2_NATIVE_SEMAPHORE_HOST_DISPATCH_PLATFORM_PASS",compiler,platform)
        n+=1
    assert n>0
print("NS2_NATIVE_SEMAPHORE_HOST_DISPATCH_HOST_PASS compilers=",n,"platforms=2 PS5_GAMEPLAY=NOT_TESTED")
