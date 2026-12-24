#!/usr/bin/env python3
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
R=Path(__file__).resolve().parents[1]
cpp=(R/"encore-active/eden/src/core/hle/service/am/service/graphics_supervisor.cpp").read_text()
hdr=(R/"encore-active/eden/src/core/hle/service/am/service/graphics_supervisor.h").read_text()
host=(R/"sources/eden/src/video_core/host1x/syncpoint_manager.h").read_text()
proto=(R/"encore-active/eden/src/core/hle/service/am/service/graphics_supervisor_protocol.h").read_text()
for marker in (
    '{202, &IGraphicsSupervisor::OpenSyncptSession, "OpenSyncptSession"}',
    '{204, &IGraphicsSupervisor::AttachSyncptMemory, "AttachSyncptMemory"}',
    '{0, &INativeSyncptSession::Handshake, "Handshake"}',
    '{0,&IVi2Session::Handshake,"Handshake"}',
    '{103, &INativeSyncptSession::QueryCounter, "QueryCounter"}',
    '{201, &INativeSyncptSession::RequestSlotEvent, "RequestSlotEvent"}',
    '{202, &INativeSyncptSession::CancelSlotEvent, "CancelSlotEvent"}',
):
    assert marker in cpp, marker
assert "NativeSyncptState" in hdr
# The standard nn::gs boot checks graphics-frame permissions before the GPU
# worker boot. As in Lichii/EglantinePS5, 1101/1102 are idempotent permission
# probes; only 1102 admits later 1111-1113 policy records.
# 1111 accepts target-rate modes 0..3 (nxnative SDK contract) as well as
# the existing 286/316/376 profile values, without touching VI2 pacing.
for marker in (
    '{1101, &IGraphicsSupervisor::ConfigureGraphicsFrameContext, "CreateGraphicsFrameContext"}',
    '{1102, &IGraphicsSupervisor::ConfigureGraphicsFrameContext, "InitializeGraphicsFrameContext"}',
    '{1111, &IGraphicsSupervisor::SetGraphicsFrameMode, "SetGraphicsFrameLengthMode"}',
    '{1112, &IGraphicsSupervisor::SetGraphicsFrameMode, "SetGraphicsFrameRestartMode"}',
    '{1113, &IGraphicsSupervisor::SetGraphicsFrameMode, "SetGraphicsFrameGpuTimesliceMode"}',
):
    assert marker in cpp, marker
for needle in (
    "IsGraphicsFrameContextCommand(command, command_id)",
    "m_bootstrap.CurrentPhase() == GB::Phase::Ready",
    "if (command_id == 1102)",
    "m_graphics_frame_initialized = true;",
    "result = ResultSuccess;",
    "DecodeGraphicsFrameSetting(command, command_id)",
    "if (m_graphics_frame_initialized)",
    "m_graphics_frame_length = setting->value",
    "m_graphics_frame_restart_mode = setting->value",
    "m_graphics_frame_timeslice_mode = setting->value",
):
    assert needle in cpp, needle
assert "m_graphics_frame_created" not in cpp
assert "m_graphics_frame_created" not in hdr
frame_context = cpp.split(
    "void IGraphicsSupervisor::ConfigureGraphicsFrameContext(HLERequestContext& ctx) {", 1
)[1].split("\n}\n\nvoid IGraphicsSupervisor::SetGraphicsFrameMode(", 1)[0]
assert frame_context.index("if (command_id == 1102)") < frame_context.index("result = ResultSuccess;")
assert "m_graphics_frame_initialized = true;" in frame_context
assert "m_bootstrap.CurrentPhase() == GB::Phase::Ready" in frame_context
for needle in (
    "command == 1101 || command == 1102",
    "value > 3 && value != 286 && value != 316 && value != 376",
    "command == 1112 && value >= 3",
    "command == 1113 && value >= 2",
):
    assert needle in proto, needle
frame_handler=cpp.split("void IGraphicsSupervisor::SetGraphicsFrameMode(HLERequestContext& ctx) {",1)[1].split(
    "\n}\n\nvoid IGraphicsSupervisor::CreateNativeMemory",1)[0]
assert "WaitForIdle" not in frame_handler

# Native memory command 113 consumes a real process-owned TransferMemory.
# It must retain that kernel object instead of trying to stack a second
# DeviceShared lock on pages already locked by KTransferMemory.
assert '{113, &IGraphicsSupervisor::BindNativeTransferMemory, "CreateNativeMemoryWithTransferMemory"}' in cpp
assert 'void BindNativeTransferMemory(HLERequestContext& ctx);' in hdr
for needle in ("packet.size() != 9", "packet[0] != 0x81",
               "packet[1] != 0x80000005U", "packet[2] != 2",
               "packet[3] == 0", "packet[4] == 0"):
    assert needle in proto, needle
bind113=cpp.split("void IGraphicsSupervisor::BindNativeTransferMemory(HLERequestContext& ctx) {",1)[1].split(
    "\n}\n\nResult IGraphicsSupervisor::BindNativeMemoryBacking",1)[0]
for needle in (
    "request->copied_handle != copy_handle",
    "transfer->GetOwner() != m_process",
    "GetInteger(transfer->GetSourceAddress()) != request->address",
    "transfer->GetSize() != request->size",
    "m_native_memory.ValidateBind(request->memory",
    "m_native_transfer_backings.try_emplace(request->memory, nullptr)",
    "transfer->Open(kernel);",
    "handle->Alloc(",
    "m_native_memory.Bind(request->memory",
):
    assert needle in bind113, needle
assert "LockForMapDeviceAddressSpace" not in bind113
assert "UnlockForDeviceAddressSpace" not in bind113
assert "std::map<u32, Kernel::KTransferMemory*> m_native_transfer_backings;" in hdr
# GSV 498 is the SDK's exact donated-work-buffer usage query: no input and
# three u64 outputs. The boot KTransferMemory must outlive the IPC handle.
assert '{498, &IGraphicsSupervisor::QueryDonatedTransferMemoryUsage, "TryQueryDonatedTransferMemoryUsage"}' in cpp
assert 'void QueryDonatedTransferMemoryUsage(HLERequestContext& ctx);' in hdr
assert 'Kernel::KTransferMemory* m_bootstrap_transfer_memory{};' in hdr
assert 'u64 m_bootstrap_transfer_memory_size{};' in hdr
init=cpp.split("void IGraphicsSupervisor::Initialize(HLERequestContext& ctx) {",1)[1].split(
    "\n}\nvoid IGraphicsSupervisor::BindProcess",1)[0]
for needle in (
    "donated_transfer = memory.GetPointerUnsafe();",
    "donated_size = request->size;",
    "donated_transfer->Open(kernel);",
    "m_bootstrap_transfer_memory = donated_transfer;",
    "m_bootstrap_transfer_memory_size = donated_size;",
):
    assert needle in init, needle
query498=cpp.split("void IGraphicsSupervisor::QueryDonatedTransferMemoryUsage(HLERequestContext& ctx) {",1)[1].split(
    "\n}\n\nstatic Result NativeMemoryError",1)[0]
for needle in (
    "packet[0] != 16 + 498 || packet[1] != 0",
    "!m_bootstrap_transfer_memory || m_bootstrap_transfer_memory_size == 0",
    "static_cast<u32>(m_bootstrap_transfer_memory_size)",
    "static_cast<u32>(m_bootstrap_transfer_memory_size >> 32)",
    "0, 0, 0, 0",
):
    assert needle in query498, needle
assert "m_bootstrap_transfer_memory->Close(kernel);" in cpp
destroy=cpp.split("void IGraphicsSupervisor::DestroyNativeMemory(HLERequestContext& ctx) {",1)[1].split(
    "\n}\n\nvoid IGraphicsSupervisor::BindNativeTransferMemory",1)[0]
# Command 112 delegates to the shared retry-safe retirement owner.
assert "const std::scoped_lock lock{m_native_memory_mutex};" in destroy
assert "result = ReleaseNativeMemory(packet[2]);" in destroy
assert destroy.index("lock{m_native_memory_mutex}") < destroy.index("ReleaseNativeMemory(packet[2])")
retire_native=cpp.split("Result IGraphicsSupervisor::ReleaseNativeMemory(u32 id) {",1)[1].split(
    "\n}\n\nvoid IGraphicsSupervisor::DestroyNativeMemory",1)[0]
for needle in (
    "m_pending_native_releases.try_emplace(",
    "nvmap.FreeHandleIfUnpinned(id)",
    "if (!pending->second.nvmap_freed) return Kernel::ResultInvalidState;",
    "if (!pending->second.lifetime.expired()) return Kernel::ResultBusy;",
    "m_native_transfer_backings.find(id)",
    "transfer->second->Close(kernel);",
    "m_native_transfer_backings.erase(transfer);",
    "m_pending_native_releases.erase(pending);",
    "m_native_memory.Destroy(id)",
):
    assert needle in retire_native, needle
assert retire_native.index("m_pending_native_releases.try_emplace(") < retire_native.index(
    "nvmap.FreeHandleIfUnpinned(id)") < retire_native.index(
    "if (!pending->second.lifetime.expired())") < retire_native.index(
    "m_native_transfer_backings.find(id)") < retire_native.index(
    "transfer->second->Close(kernel);") < retire_native.index(
    "m_native_transfer_backings.erase(transfer);") < retire_native.index(
    "m_native_memory.Destroy(id)")
# Current libounce proves that the bootstrap child handles below are HIPC
# MOVE descriptors: root 202 sync, 305 VI2, 497 GPU and 1402 nvservices.
# AddMoveObject transfers the creator reference; no extra KClientSession Open
# is needed for these server-managed child sessions.
for service in ("OpenSyncptSession", "OpenDisplaySession", "OpenGpuSession",
                "OpenNvsrvSession"):
    begin = f"void IGraphicsSupervisor::{service}(HLERequestContext& ctx) {{"
    assert cpp.count(begin) == 1, service
    body = cpp.split(begin, 1)[1].split("\n}", 1)[0]
    assert "IPC::ResponseBuilder rb{ctx, 2, 0, 1};" in body, service
    assert "IPC::ResponseBuilder rb{ctx, 2, 1, 0};" not in body, service
    assert "ctx.AddMoveObject(client);" in body, ("HLE move descriptor", service)
    # The KClientSession creator reference must be released if the outgoing
    # MOVE handle vector cannot allocate; the success descriptor is never
    # emitted after host OOM. Applies to real 202/305/497/1402 bootstrap.
    for needle in ("catch (const std::bad_alloc&)",
                   "client->Close(system.Kernel());",
                   "result = Kernel::ResultOutOfResource;"):
        assert needle in body,(service,"move-oom",needle)
    assert body.index("ctx.AddMoveObject(client);") < body.index(
        "client->Close(system.Kernel());") < body.index(
        "IPC::ResponseBuilder rb{ctx, 2, 0, 1};")
# Feature/video children not used by the current P0 bootstrap are left on
# their existing contract until a client packet proves their descriptor ABI.
# WriteToOutgoingCommandBuffer consumes one queued move reference after
# installing the guest handle.
writer=(R/"sources/eden/src/core/hle/service/hle_ipc.cpp").read_text()
assert writer.index("for (auto& object : outgoing_copy_objects)") < writer.index(
    "for (auto& object : outgoing_move_objects)")
assert "object->Close(kernel);" in writer.split(
    "for (auto& object : outgoing_move_objects)", 1)[1].split("cmd_buf[current_offset++] = handle;", 1)[0]
# libounce gsvSyncCreateEvent: sync child command 22 returns a MOVE
# readable slot event. The service keeps its original event object and opens
# one additional readable reference for transfer to the guest.
sync_slot=cpp.split("void GetSlotEvent(HLERequestContext& ctx) {",1)[1].split(
    "\n    }\n    void RequestSlotEvent",1)[0]
for needle in (
    "readable->Open(system.Kernel())",
    "ctx.AddMoveObject(readable);",
    "readable->Close(system.Kernel());",
    "IPC::ResponseBuilder rb{ctx, 2, 0, 1};",
    "catch (const std::bad_alloc&)",
    "Kernel::ResultOutOfResource.raw",
):
    assert needle in sync_slot,needle
assert "ctx.AddCopyObject(readable);" not in sync_slot
assert "IPC::ResponseBuilder rb{ctx, 2, 1, 0};" not in sync_slot
assert sync_slot.index("readable->Open(system.Kernel())") < sync_slot.index(
    "ctx.AddMoveObject(readable);") < sync_slot.index(
    "IPC::ResponseBuilder rb{ctx, 2, 0, 1};")

for marker in ("ValuesOffset = 0x40","RoSummaryOffset = 0x1040","RoBitsOffset = 0x1100",
               "RwBitsOffset = 0x100","PollInterval{std::chrono::microseconds{500}}"):
    assert marker in cpp, marker
assert '#include "video_core/host1x/host1x.h"' in cpp, "graphics supervisor must own the complete Host1x type directly"
assert cpp.index('#include "video_core/host1x/host1x.h"') < cpp.index('#include "video_core/host1x/syncpoint_manager.h"')
assert "SetGuestMirror(" in cpp
assert "WithGuestValuesStable" in cpp
assert "using ActionHandle = u64;" in host
assert "m_syncpt->Shutdown();" in cpp
# Lichii nx2 VI2 explicitly echoes the two TIPC-0 token words. The current
# selected PS5 class must not fall into the NotImplemented transport fallback.
vi2_begin = cpp.index("class IVi2Session final")
vi2_end = cpp.index("};", vi2_begin)
# The class has nested types, so search only the handler definition substring.
vi2_sig = "void Handshake(HLERequestContext& ctx) {"
vi2_handler = cpp[vi2_begin:].split(vi2_sig, 1)[1].split("\n    }", 1)[0]
for needle in ('const u32 token_lo = packet[2];',
               'const u32 token_hi = packet[3];',
               'NativeTipcReplyWords(ctx, {token_lo, token_hi});'):
    assert needle in vi2_handler
assert vi2_handler.index("token_lo = packet[2]") < vi2_handler.index("NativeTipcReplyWords")
assert vi2_handler.index("token_hi = packet[3]") < vi2_handler.index("NativeTipcReplyWords")
# The shared VI2 reply builder supplies one result word plus exactly two
# token words. ResponseBuilder mutates the input in-place.
assert "IPC::ResponseBuilder rb{ctx, static_cast<u32>(2 + words.size())};" in cpp
assert "rb.PushRaw<u32>(ResultSuccess.raw);" in cpp
assert "std::memset(cmdbuf, 0, sizeof(u32) * IPC::COMMAND_BUFFER_LENGTH);" in (
    R/"encore-active/eden/include/core/hle/service/ipc_helpers.h").read_text()
# Session registration must not strand KSession and quota after a failed
# server RegisterSession, including host allocation failures.
meta = cpp.split("static Result CreateMetadataSession(", 1)[1].split("static void NativeTipcReplyWords(", 1)[0]
for needle in ("SCOPE_EXIT {", "session->GetClientSession().Close(kernel);",
               "session->GetServerSession().Close(kernel);",
               "transferred_to_server = true;",
               "catch (const std::bad_alloc&)",
               "R_TRY(registered);"):
    assert needle in meta
assert meta.index("SCOPE_EXIT {") < meta.index("server.RegisterSession(")
assert meta.index("R_TRY(registered);") < meta.index("transferred_to_server = true;")
# NS2 display (gsv 305) and GPU (gsv 497) session creation must
# reply with a MOVE handle only after a real KClientSession exists. The
# previous failure path wrote a null move object and a success-shaped TIPC
# handle descriptor. Guard both bootstrap rejection and host OOM.
for service in ("OpenDisplaySession", "OpenGpuSession"):
    sig = f"void IGraphicsSupervisor::{service}(HLERequestContext& ctx) {{"
    assert cpp.count(sig) == 1
    body = cpp.split(sig, 1)[1].split("\n}", 1)[0]
    assert "catch (const std::bad_alloc&)" in body
    assert "result = Kernel::ResultOutOfResource;" in body
    assert "if (result.IsError()) {" in body
    failure = body.split("if (result.IsError()) {", 1)[1].split("\n    }", 1)[0]
    assert "IPC::ResponseBuilder rb{ctx, 2};" in failure
    assert "rb.Push(result.raw);" in failure
    assert "return;" in failure
    assert body.index("if (result.IsError()) {") < body.index(
        "IPC::ResponseBuilder rb{ctx, 2, 0, 1};")
    assert body.count("ctx.AddMoveObject(client);") == 1
# The GPU weak-owner vector must be provisioned before a server-managed
# kernel session is registered, otherwise a bad_alloc can leak that session.
gpu_open = cpp.split("void IGraphicsSupervisor::OpenGpuSession(HLERequestContext& ctx) {", 1)[1].split("\n}", 1)[0]
assert gpu_open.index("m_gpu_sessions.reserve(m_gpu_sessions.size() + 1);") < gpu_open.index(
    "CreateMetadataSession(system, ctx, handler, &client)")

# A real default VI display exists. Native VI2 capacity commands 1 and 3
# must not report zero, which prevents some NS2 clients from opening a
# display/notification endpoint. Lichii and Eglantine return 1,1,7;
# libounce needs an inclusive index limit backed by the real 32-bit ledger.
# Native VI2 command 53 must record compositor-released buffers, not
# invent a success timestamp on an unconsumed QueueBuffer.
vi2 = cpp[vi2_begin:cpp.index("class INativeChatGsvSession final", vi2_begin)]
assert '{53,&IVi2Session::GetRecordedTimestamps,"GetRecordedTimestamps"}' in vi2
# R457 Bananza/MKW: VI2 notification cmd 11 must return a COPY event for
# the recorded newer SDK payload [2]=1, [3]=1 as well as older payloads.
# The old [2]==0 gate dropped the handle and led to SVC 0x18/E401 loops.
vi2_notification = vi2.split("void Event(HLERequestContext& ctx) {", 1)[1].split("\n    }", 1)[0]
assert "if (p[0] == 0x1b) {" in vi2_notification
assert "const bool move_reply = p[0] == 0x1b && p[1] == 1 &&" in vi2_notification
assert "p[2] == Vi2NotificationLimit;" in vi2_notification
assert "if (result.IsSuccess() && move_reply)" in vi2_notification
assert "IPC::ResponseBuilder rb{ctx,2,0,1};" in vi2_notification
assert "readable.Open(kernel)" in vi2_notification
assert "rb.PushMoveObjects(ctx,readable);" in vi2_notification
assert vi2_notification.count("readable.Close(kernel);") == 2
assert vi2_notification.index("readable.Open(kernel)") < vi2_notification.index("rb.PushMoveObjects(ctx,readable);")
assert 'm_context.CreateEvent("Vi2Notify")' in vi2_notification
assert "IPC::ResponseBuilder rb{ctx,2,1,0};" in vi2_notification
assert "rb.PushCopyObjects(ctx,m_event->GetReadableEvent());" in vi2_notification

# All known Lichii nx2 VI2 IDs must have a named dispatch. Unknown
# firmware semantics stay fail-closed: no copied request or fake Success.
opaque_vi2_ids = (13, 108, 113, 230, 231, 232, 302,
                  353, 355, 356, 358, 359)
for command in opaque_vi2_ids:
    assert f"{{{command},&IVi2Session::Unsupported," in vi2, command
unsupported = vi2.split("void Unsupported(HLERequestContext& ctx) {", 1)[1].split("\n    }", 1)[0]
assert "rb.Push(Kernel::ResultNotImplemented.raw);" in unsupported
# ScarletNX gsv.swipc 107/301/354: exact static display capability ABI.
for marker in (
    '{107,&IVi2Session::QueryDisplayModeCapability,"GetDisplayModeCapability"}',
    '{301,&IVi2Session::SetRefreshRateCapability,"SetDisplayRefreshRateCapability"}',
    '{354,&IVi2Session::QueryRefreshRateBits,"GetDisplayRefreshRateBits"}',
    "ValidateDisplayStatus(ctx, 107)", "ValidateDisplayStatus(ctx, 354)",
    "GraphicsSupervisorProtocol::IsDefaultVi2RefreshRateSelection(",
):
    assert marker in vi2, marker
assert "Vi2SupportedRateBits = 1ULL" in proto
history = vi2.split("void GetRecordedTimestamps(HLERequestContext& ctx) {",1)[1].split("\n    }",1)[0]
for evidence in ("recorder = p[5]", "W(p, 6) & 0x1f", "W(p, 8)",
                 "NativeTipcReplyWords(ctx, {0, 0, 1})",
                 "ctx.WriteBufferB(ticks.data(), requested, 0)"):
    assert evidence in history, evidence
release = vi2.split("void Release(bool nonblocking) {",1)[1].split("void Present(HLERequestContext& ctx) {",1)[0]
assert "DetachNextBuffer(&buffer,&release_fence,nonblocking)" in release
# Every TIPC caller shares lock_service with the periodic release pump.
# An allocation-blocked producer must never hold that VI2 service lock.
assert vi2.count("Release(true);") == 4  # Present, Availability, Unregister, timer
assert "    void Availability(HLERequestContext& ctx) {\n        Release(true);" in vi2
assert "                Release(true);\n                result=Kernel::ResultBusy;" in vi2
assert "        if(p[0]==0xf5&&p[1]==24){\n            Release(true);" in vi2
assert "if (fence_count > fence.fences.size()) break;" in release
assert release.index("if (!done) break;") < release.index("IncrementNativeDisplayRelease(")
present = vi2.split("void Present(HLERequestContext& ctx) {",1)[1]
assert "m_recorded_ticks[recorder - 1] = system.CoreTiming().GetClockTicks()" in release
assert "c.recorders[slot] = 0;" in release
assert "c->recorders[slot]=static_cast<u8>(p[18] & 0xf);" in present
assert "std::array<std::optional<u64>, 15> m_recorded_ticks{};" in vi2

vi2_capacity = cpp[vi2_begin:].split("void Limit(HLERequestContext& ctx) {",1)[1].split(
    "\n    }",1)[0]
for check in ("const u32 command = ctx.GetCommand();",
              "p[0] == 16 + command && p[1] == 0",
              "const u32 available = command == 1 ? Vi2NotificationLimit :",
              "command == 3 ? static_cast<u32>(m_native_events.size() - 1) :",
              "command == 5 ? 7u : 0u;",
              "rb.Push<u32>(result.IsSuccess() ? available : 0u);"):
    assert check in vi2_capacity, check
assert "static constexpr u32 Vi2NotificationLimit = 31;" in vi2
assert "u32 m_slots{};" in vi2
assert "p[4]<32&&p[5]<32" in vi2
for handler in ('{1,&IVi2Session::Limit,"GetNotificationLimit"}',
                '{3,&IVi2Session::Limit,"GetSessionLimit"}',
                '{5,&IVi2Session::Limit,"GetRequestGroupLimit"}'):
    assert handler in cpp
assert "rb.Push<u32>(ctx.GetCommand()==5?7:0);" not in cpp
assert "rw->GetOwner() != process" in cpp and "ro->GetOwner() != process" in cpp
assert "std::array<Kernel::KEvent*, MaxSlots> m_events{};" in cpp
# GSV 1402 is a *real* NVDRV-backed nvsrv child session, needed by
# newer NS2 graphics SDKs before they can reach any GPFIFO submit.
# Compare Lichii nx2 GSV 1402; do not substitute a zero-reply stub.
nvhdr=(R/"encore-active/eden/src/core/hle/service/nvdrv/nvdrv_interface.h").read_text()
nvcpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/nvdrv_interface.cpp").read_text()
assert '{1402, &IGraphicsSupervisor::OpenNvsrvSession, "OpenNvsrvSession"}' in cpp
assert 'void OpenNvsrvSession(HLERequestContext& ctx);' in hdr
nvsrv=cpp.split("void IGraphicsSupervisor::OpenNvsrvSession(HLERequestContext& ctx) {",1)[1].split("\n}",1)[0]
for needle in (
    'packet[0] == 16 + 1402 && packet[1] == 0',
    'm_bootstrap.CurrentPhase() == GB::Phase::Ready',
    'GetService<Nvidia::NVDRV>("nvdrv:s", true)',
    'std::make_unique<Nvidia::NVDRV>(',
    'system, module, "nx2:nvsrv"',
    'handler->InitializeForProcess(m_process)',
    'CreateMetadataSession(system, ctx,',
    'catch (const std::bad_alloc&)',
    'IPC::ResponseBuilder rb{ctx, 2, 0, 1};',
    'ctx.AddMoveObject(client);',
):
    assert needle in nvsrv,needle
assert nvsrv.index('handler->InitializeForProcess(m_process)') < nvsrv.index(
    'CreateMetadataSession(system, ctx,')
assert nvsrv.index('if (result.IsError()) {') < nvsrv.index(
    'IPC::ResponseBuilder rb{ctx, 2, 0, 1};')
# Firmware boot can open native NvDrv2User (1402) BEFORE GPU session (497).
# A process is therefore already native for the first NVDRV ioctl. Tie the
# ticket to the actual child session lifetime, not GSV parent / program ID.
assert '#include "core/hle/service/nvdrv/devices/native_gpu_process_registry.h"' in cpp
for marker in (
    'Nvidia::Devices::NativeGpuProcessRegistry::Instance();',
    'registry.Register(m_process)',
    'std::shared_ptr<Nvidia::NVDRV> handler{',
    'pending.release()',
    '[native_process = m_process, donated](Nvidia::NVDRV* child) mutable noexcept',
    'delete child;',
    '.Unregister(native_process);',
):
    assert marker in nvsrv,marker
assert nvsrv.index('registry.Register(m_process)') < nvsrv.index(
    'std::shared_ptr<Nvidia::NVDRV> handler{') < nvsrv.index(
    'handler->InitializeForProcess(m_process)') < nvsrv.index(
    'CreateMetadataSession(system, ctx, handler, &client)')
assert nvsrv.index('delete child;') < nvsrv.index('.Unregister(native_process);')
assert nvsrv.index('result = Kernel::ResultOutOfResource;') < nvsrv.index(
    'std::shared_ptr<Nvidia::NVDRV> handler{')
# The independent GPU session also keeps a ref to the same process-generation
# key. After this child closes, 497 may remain live with no lost epoch.
shared=(R/"encore-active/eden/src/core/hle/service/am/service/gpu_worker_shared.cpp").read_text()
registry=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/native_gpu_process_registry.h").read_text()
assert "native_registered = Nvidia::Devices::NativeGpuProcessRegistry::Instance().Register(process);" in shared
assert "if (--it->second.references == 0) owners.erase(it);" in registry
# 1402 must reject a second active user session (firmware 0x200f3),
# while a closed child must not be kept alive by the parent supervisor.
assert 'std::weak_ptr<Nvidia::NVDRV> m_nvsrv_session;' in hdr
assert 'if (!m_nvsrv_session.expired()) {' in nvsrv
assert 'result = Result{0x200f3};' in nvsrv
assert nvsrv.index('result = Result{0x200f3};') < nvsrv.index(
    'handler->InitializeForProcess(m_process)')
assert nvsrv.index('CreateMetadataSession(system, ctx, handler, &client)') < nvsrv.index(
    'm_nvsrv_session = handler;')
assert 'std::move(handler)' not in nvsrv
assert 'bool InitializeForProcess(Kernel::KProcess* process);' in nvhdr
nvinitialize=nvcpp.split('bool NVDRV::InitializeForProcess(Kernel::KProcess* process) {',1)[1].split("\n}",1)[0]
assert nvinitialize.index('if (!process || is_initialized)') < nvinitialize.index(
    'nvdrv->GetContainer().OpenSession(process)')
assert nvinitialize.index('session_id = nvdrv->GetContainer().OpenSession(process);') < nvinitialize.index(
    'is_initialized = true;')
assert 'container.CloseSession(session_id);' in nvcpp
assert '{13, &NVDRV::SetGraphicsFirmwareMemoryMarginEnabled' in nvcpp


# GSV 902/905/906 opens a creator session; its TIPC 1 creates the
# actual decoder child. Both return session MOVE handles. A COPY header
# with AddMoveObject leaves the guest reading a bogus handle slot, and an
# allocation failure while queuing MOVE must close the creator reference.
for method in ("OpenVideoDecoderSession", "OpenVideoDecoderChildSession"):
    child=cpp.split(f"void IGraphicsSupervisor::{method}(HLERequestContext& ctx) {{",1)[1].split(
        "\n}",1)[0]
    for token in ("CreateMetadataSession(system, ctx,",
                  "ctx.AddMoveObject(client);",
                  "catch (const std::bad_alloc&)",
                  "client->Close(system.Kernel());",
                  "result = Kernel::ResultOutOfResource;",
                  "IPC::ResponseBuilder rb{ctx, 2, 0, 1};",
                  "IPC::ResponseBuilder rb{ctx, 2};"):
        assert token in child,(method,token)
    assert "IPC::ResponseBuilder rb{ctx, 2, 1, 0};" not in child
    assert child.index("ctx.AddMoveObject(client);") < child.index(
        "client->Close(system.Kernel());") < child.index(
        "IPC::ResponseBuilder rb{ctx, 2, 0, 1};")
    assert child.index("if (result.IsError()) {") < child.index(
        "IPC::ResponseBuilder rb{ctx, 2, 0, 1};")

# Lichii nx2 GSV 991 returns the real decoder pool backing size and
# 8192-byte alignment. The query and GSV 911 must use the same layout.
assert '{991, &IGraphicsSupervisor::CalculateDecoderImagePoolBuffer, "CalculateDecoderImagePoolBuffer"}' in cpp
assert 'void CalculateDecoderImagePoolBuffer(HLERequestContext& ctx);' in hdr
pool_query=cpp.split("void IGraphicsSupervisor::CalculateDecoderImagePoolBuffer(HLERequestContext& ctx) {",1)[1].split("\n}",1)[0]
for token in ("packet[0] == 16 + 991 && packet[1] == 17",
              "CalculateNativeVideoImageLayout(std::span<const u32>{packet + 2, 16}, packet[18])",
              "Kernel::ResultInvalidCombination", "IPC::ResponseBuilder rb{ctx, 6};",
              "DecoderPoolAlignment = 64ull * 128", "layout->total_bytes"):
    assert token in pool_query,token
pool_create=cpp.split("void IGraphicsSupervisor::CreateVideoImagePool(HLERequestContext& ctx) {",1)[1].split("\n}",1)[0]
assert "CalculateNativeVideoImageLayout(preference, count)" in pool_create


# SwitchBrew GSV 1001/1002 are VIDEO ENCODER, not decoder aliases.
# Without a native encoder implementation, both must fail closed and never
# construct a decoder child session or mutate the decoder admission state.
for cmd, name in ((1001, "CreateVideoEncoderContext"),
                  (1002, "InitializeVideoEncoderContext")):
    assert f'{{{cmd}, &IGraphicsSupervisor::UnavailableVideoEncoder, "{name}"}}' in cpp
    assert f'{{{cmd}, &IGraphicsSupervisor::InitializeVideoCodecContext' not in cpp
    assert f'{{{cmd}, &IGraphicsSupervisor::OpenVideoDecoderSession' not in cpp
stub = cpp.split("void IGraphicsSupervisor::UnavailableVideoEncoder(HLERequestContext& ctx) {", 1)[1].split("\n}", 1)[0]
assert "// not implemented yet on Encore" in stub
assert "Kernel::ResultNotImplemented.raw" in stub
assert "ctx.AddMoveObject" not in stub
assert "void UnavailableVideoEncoder(HLERequestContext& ctx);" in hdr

# Lichii nx2 graphics-session table parity: every named ID is either
# implemented by a real owner or explicitly rejected, never a fake Success.
known_lichii_gsv_ids = (
    5, 120, 121, 122, 123, 124, 125, 131, 133,
    311, 312, 321, 361, 424, 425, 436,
    461, 462, 463, 464, 465, 466, 467, 468, 494,
    801, 802, 803, 811, 812, 813, 814, 861, 891,
    1091, 1121, 1503, 1601, 1602, 1603, 1611, 1612
)
gsv_ctor = cpp.split("IGraphicsSupervisor::IGraphicsSupervisor(", 1)[1].split(
    "RegisterHandlersTipc(functions);", 1)[0]
for cmd in known_lichii_gsv_ids:
    owner = ("CalculateFeatureImagePoolRequirements" if cmd == 891
             else "OpenGpuTimeSession" if cmd == 1121
             else "CheckInterModuleImagePermission" if cmd == 1503
             else "CheckGpuPermission494" if cmd == 494
             else "UnavailableDocumentedFeature")
    assert f"{{{cmd}, &IGraphicsSupervisor::{owner}," in gsv_ctor, cmd
gsv_rejection = cpp.split(
    "void IGraphicsSupervisor::UnavailableDocumentedFeature(HLERequestContext& ctx) {", 1
)[1].split("\n}", 1)[0]
assert "rb.Push(Kernel::ResultNotImplemented.raw);" in gsv_rejection

# Lichii GSV 1121 is a MOVE gpu_time child, not a zeroed success.
assert '{1121, &IGraphicsSupervisor::OpenGpuTimeSession, "OpenGpuTimeSession"}' in cpp
assert "class INativeGpuTimeSession final" in cpp
assert '{0, &INativeGpuTimeSession::Handshake, "Handshake"}' in cpp
assert "QueryApplicationGpuTimeSpan" in cpp
gpu_time = cpp.split("void IGraphicsSupervisor::OpenGpuTimeSession(HLERequestContext& ctx) {",1)[1].split("\n}",1)[0]
for evidence in ("p[0] == 16 + 1121", "CreateMetadataSession(system, ctx,",
                 "ctx.AddMoveObject(client)", "IPC::ResponseBuilder rb{ctx, 2, 0, 1}",
                 "client->Close(system.Kernel())"):
    assert evidence in gpu_time, evidence
# SDK 20/21 graphics-frame session: TIPC 11 (wire 27), two u64 input
# timestamps -> one u64 scheduling duration, as in nxnative and ScarletNX.
# The child must not treat its supported command as NotImplemented.
gpu_time_child = cpp.split("class INativeGpuTimeSession final", 1)[1].split(
    "class INativeSyncptSession final", 1)[0]
for marker in (
    "GraphicsSupervisorProtocol::DecodeApplicationGpuScheduledSpan(packet)",
    "NativeTipcReplyWords(ctx, {static_cast<u32>(*span), static_cast<u32>(*span >> 32)});",
    "rb.Push(Kernel::ResultInvalidCombination.raw);",
):
    assert marker in gpu_time_child, marker
assert "ResultNotImplemented" not in gpu_time_child
assert "void OpenGpuTimeSession(HLERequestContext& ctx);" in hdr

print("NS2_SYNCPT_BOOTSTRAP_SOURCE_PASS graphics_frame=1101,1102,1111,1112,1113 native_memory=113-transfer-owner donated_usage=498 supervisor=202,204 syncpt=0,1,22,103,201,202 vi2_handshake=1 vi2_capacity=31,1,7 vi2_event_copy_move=1 session_rollback=1 mirror=1 direct_host1x=1")

# EglantinePS5 + Lichii nx2 dispatch 1501..1503 as permission probes,
# not as stateful image creation. libounce calls 1501/1502 with no payload.
# Preserve a ready authenticated GSV and the TIPC packet contract.
for cmd, name in ((1501,"CreateInterModuleImageContext"),
                  (1502,"InitializeInterModuleImageContext"),
                  (1503,"CheckPermission1503")):
    assert f'{{{cmd}, &IGraphicsSupervisor::CheckInterModuleImagePermission, "{name}"}}' in cpp
    assert f'{{{cmd}, &IGraphicsSupervisor::UnavailableDocumentedFeature' not in cpp
inter=cpp.split("void IGraphicsSupervisor::CheckInterModuleImagePermission(HLERequestContext& ctx) {",1)[1].split("\n}",1)[0]
assert "m_bootstrap.CheckInterModuleImagePermission(packet, ctx.GetCommand())" in inter
assert "TranslateBootstrap(" in inter and "rb.Push(result.raw);" in inter
assert "void CheckInterModuleImagePermission(HLERequestContext& ctx);" in hdr
boot = (R / "encore-active/eden/src/core/hle/service/am/service/graphics_supervisor_bootstrap.h").read_text()
# 494 is GPU-only and empty; unknown camera/video permission 801/1601
# must continue failing closed until their real capabilities exist.
assert '{494, &IGraphicsSupervisor::CheckGpuPermission494, "CheckPermission494"}' in cpp
assert '{801, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CheckPermission801"}' in cpp
assert '{1601, &IGraphicsSupervisor::UnavailableDocumentedFeature, "CheckPermission1601"}' in cpp
assert 'void CheckGpuPermission494(HLERequestContext& ctx);' in hdr
assert 'Status CheckGpuPermission494(std::span<const U32> packet) const' in boot
permission494 = cpp.split("void IGraphicsSupervisor::CheckGpuPermission494(HLERequestContext& ctx) {", 1)[1].split("\n}", 1)[0]
assert "m_bootstrap.CheckGpuPermission494(packet)" in permission494
assert "TranslateBootstrap(" in permission494 and "rb.Push(result.raw);" in permission494
assert "ctx.AddMoveObject" not in permission494
assert "Status CheckInterModuleImagePermission(" in boot
assert "command != 1501 && command != 1502 && command != 1503" in boot
assert "phase == Phase::Ready ? Status::Success : Status::InvalidState" in boot
assert "inter_module_image_created" not in boot
assert "inter_module_image_ready" not in boot
print("NS2_GSV_PERMISSION_UPSTREAM_PARITY_SOURCE_PASS 1501=1 1502=1 1503=1 ready=1 idempotent=1")

# Compile the complete selected production bootstrap header (not a copied
# state-machine model) under UBSan. Validate empty TIPC permission probes,
# arbitrary order, repeated calls, malformed headers, and no pre-root grant.
gsv_fixture = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include "core/hle/service/am/service/graphics_supervisor_bootstrap.h"
int main() {
    using namespace Service::AM::GraphicsSupervisorBootstrap;
    State root(0x1234);
    const std::array<U32, 2> cmd1501{16+1501, 0};
    const std::array<U32, 2> cmd1502{16+1502, 0};
    const std::array<U32, 2> cmd1503{16+1503, 0};
    const std::array<U32, 2> cmd494{16+494, 0};
    assert(root.CheckGpuPermission494(cmd494) == Status::InvalidState);
    assert(root.CheckInterModuleImagePermission(cmd1501, 1501) == Status::InvalidState);
    std::array<U32,16> init{};
    init[0]=0x14; init[1]=0x8000000c; init[2]=2;
    init[3]=1; init[4]=0x1234; init[6]=7; init[7]=0x80000000;
    assert(root.Initialize(init, true) == Status::Success);
    assert(root.CheckInterModuleImagePermission(cmd1501, 1501) == Status::InvalidState);
    const std::array<U32, 2> complete{0x75,0};
    assert(root.Complete(complete) == Status::Success);
    for (int i=0; i<3; ++i)
        assert(root.CheckGpuPermission494(cmd494) == Status::Success);
    assert(root.CheckGpuPermission494(std::array<U32,2>{16+494,1}) == Status::InvalidPacket);
    assert(root.CheckGpuPermission494(std::array<U32,2>{16+801,0}) == Status::InvalidPacket);
    assert(root.CheckGpuPermission494(std::array<U32,1>{16+494}) == Status::InvalidPacket);
    // Opposite order must NOT be treated as missing a resource.
    for (auto _ : {0, 1, 2}) {
        (void)_;
        assert(root.CheckInterModuleImagePermission(cmd1502,1502) == Status::Success);
        assert(root.CheckInterModuleImagePermission(cmd1503,1503) == Status::Success);
        assert(root.CheckInterModuleImagePermission(cmd1501,1501) == Status::Success);
    }
    const std::array<U32, 2> wrong_header{16+1502,0};
    const std::array<U32, 2> malformed_count{16+1501,1};
    const std::array<U32, 1> truncated{16+1501};
    assert(root.CheckInterModuleImagePermission(wrong_header,1501) == Status::InvalidPacket);
    assert(root.CheckInterModuleImagePermission(malformed_count,1501) == Status::InvalidPacket);
    assert(root.CheckInterModuleImagePermission(truncated,1501) == Status::InvalidPacket);
    assert(root.CheckInterModuleImagePermission(cmd1501,1504) == Status::InvalidPacket);
}
"""
compilers=list(dict.fromkeys(filter(None,(shutil.which("clang++"),shutil.which("g++")))))
assert compilers, "missing C++ compiler for selected GSV bootstrap witness"
with tempfile.TemporaryDirectory(prefix="encore-ns2-gsv-permission-") as tmp:
    source=Path(tmp)/"gsv_permission.cpp"
    source.write_text(gsv_fixture)
    for compiler in compilers:
        exe=Path(tmp)/(Path(compiler).name+"-gsv")
        subprocess.run([compiler,"-std=c++20","-Wall","-Wextra","-Werror","-O1",
                        "-fsanitize=undefined","-fno-sanitize-recover=all",
                        "-I",str(R/"encore-active/eden/src"),str(source),"-o",str(exe)],
                       check=True,timeout=60)
        subprocess.run([str(exe)],check=True,timeout=20)
print("NS2_GSV_PERMISSION_REAL_BOOTSTRAP_HOST_PASS 494=repeat+preboot+malformed 1501=3 1502=3 1503=3 wrong_order=accepted pre_boot=refused malformed=refused")


# libounce 32e7ac41 _gsvBootstrapRoot requires 126 between 101 and
# 1501/1502; mode 0 skips 120. Both compared emulator upstreams return 0.
assert '{126, &IGraphicsSupervisor::QuerySessionMode, "GetSessionFlag"}' in cpp
query_mode=cpp.split("void IGraphicsSupervisor::QuerySessionMode(HLERequestContext& ctx) {",1)[1].split("\n}",1)[0]
assert "m_bootstrap.QuerySessionMode(packet, mode)" in query_mode
assert "NativeTipcReplyWords(ctx, {mode});" in query_mode
assert "rb.Push(result.raw);" in query_mode

# libounce 32e7ac41 _gsvSyncCreate calls 1 then 21(u32 configured).
# Bound the actual live event table, not just an acknowledgement.
assert '{21, &INativeSyncptSession::ConfigureSlots, "ConfigureSlots"}' in cpp
slots=cpp.split("void ConfigureSlots(HLERequestContext& ctx) {",1)[1].split("    void QueryCounter",1)[0]
assert "DecodeSyncptSlotCount(packet)" in slots
assert "m_events.begin() + *count" in slots
assert "m_configured_slots = *count;" in slots
assert "if (slot >= m_configured_slots) return nullptr;" in cpp

# Retain transfer objects for the full lifetime of weak async mirror callbacks.
mirror = cpp.split("struct NativeSyncptState :",1)[1].split("class IVi2Session",1)[0]
assert "rw.GetPointerUnsafe() == ro.GetPointerUnsafe()" in mirror
assert mirror.index("rw_backing->Open(system.Kernel())") < mirror.index("ro_backing->Open(system.Kernel())") < mirror.index("transfer_backings = {rw_backing, ro_backing}") < mirror.index("memory = &ro->GetOwner()->GetMemory()")
assert "rw_backing->Close(system.Kernel())" in mirror
assert "for (auto* backing : transfer_backings) if (backing) backing->Close(system.Kernel());" in mirror
assert "if (memory) system.Host1x().GetSyncpointManager().SetGuestMirror({});" in mirror

# libounce gsvSyncCheckNative explicitly treats invalid producer as UINT64_MAX.
slot_owner=cpp.split("class INativeSyncptSession",1)[1].split("struct NativeSyncptState",1)[0]
assert "std::numeric_limits<u64>::max();" in slot_owner
assert "GraphicsSupervisorProtocol::DecodeSyncpointWait(" in slot_owner
assert slot_owner.index("Cancel(request);",slot_owner.index("void RequestSlotEvent")) < slot_owner.index("if (syncpoint >= Syncpoints::NativeSyncpointCount)")
cancel=slot_owner.split("bool Cancel(SlotRequest& request)",1)[1]
assert "if (request.handle != 0)" in cancel
assert "DeregisterNativeGuestAction" in cancel and "DeregisterWrappingGuestAction" in cancel
assert "if (!request.pending.exchange" not in cancel

# libounce command 103 advertises mode 0. Keep its producer value and 201
# event on the command-processor guest counter, matching Lichii/Eglantine.
# Explicit mode 1 waits retain the renderer-retired native 64-bit path.
assert "GetGuestSyncpointValue(syncpoint)" in slot_owner
assert "request.wide = wait->wide;" in slot_owner
assert "wait->wide" in slot_owner
assert "manager.RegisterNativeGuestAction(syncpoint, value, wait->wide" in slot_owner
assert "(wait->wide || request.native)" in slot_owner
assert "manager.RegisterWrappingGuestAction(syncpoint, static_cast<u32>(value)" in slot_owner
assert "manager.DeregisterWrappingGuestAction(request.syncpoint, request.handle)" in slot_owner
assert "ctx.AddCopyObject(readable);" not in slot_owner
assert "IPC::ResponseBuilder rb{ctx, 2, 1, 0};" not in slot_owner
assert "GetNativeGuestSyncpointValue(id)" in mirror

# GSV producer completion follows Host1x retirement, not the command-parser
# guest/max-like edge. OunceVK joins this counter with a GPU-written marker.
sync_owner=(R/"encore-active/eden/src/video_core/host1x/syncpoint_manager.cpp").read_text()
guest_inc=sync_owner.split("void SyncpointManager::IncrementGuest(u32 id) {",1)[1].split("\n}",1)[0]
host_inc=sync_owner.split("void SyncpointManager::IncrementHost(u32 id) {",1)[1].split("\n}",1)[0]
assert "guest_action_storage[id]," in guest_inc
assert "std::nullopt, &wrapping_guest_actions[id]);" in guest_inc
assert "guest_action_storage[id], id)" not in guest_inc
assert "host_action_storage[id], id)" in host_inc
video=(R/"encore-active/eden/src/core/hle/service/am/service/graphics_video_decoder_session.cpp").read_text()
video_publish=video.split("void IGraphicsVideoDecoderSession::CompleteFence(",1)[1].split(
    "void IGraphicsVideoDecoderSession::CancelPendingFences(",1)[0]
assert "m_completion.Complete(value," in video_publish
assert video_publish.index("syncpoints.IncrementGuest(m_syncpoint);") < video_publish.index(
    "syncpoints.IncrementHost(m_syncpoint);")
pump=video.split("void IGraphicsVideoDecoderSession::Pump() {",1)[1].split(
    "void IGraphicsVideoDecoderSession::SubmitInput(",1)[0]
assert pump.index("m_owner->WriteVideoSurface(") < pump.index("CompleteFence(completion)")
assert "syncpoints.IncrementGuest(m_syncpoint)" not in pump

# Decoder/VIC teardown must not strand a submitted fence when StopDevice
# drops queued CDMA words. This is the bounded Lichii #2622 completion
# semantics, selected through the explicit native H05 syncpoint owner.
nvdrv_sync_h=(R/"encore-active/eden/src/core/hle/service/nvdrv/core/syncpoint_manager.h").read_text()
nvdrv_sync_cpp=(R/"encore-active/eden/src/core/hle/service/nvdrv/core/syncpoint_manager.cpp").read_text()
nvdec_close=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_nvdec.cpp").read_text()
vic_close=(R/"encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_vic.cpp").read_text()
active_cmake=(R/"encore-active/eden/native-hle-overrides.cmake").read_text()
assert "u32 CompleteSyncpoint(u32 id);" in nvdrv_sync_h
for marker in ("constexpr u32 MaxShortfall = 1U << 16;",
               "GetGuestSyncpointValue(id)", "IncrementGuest(id)",
               "GetHostSyncpointValue(id)", "IncrementHost(id)",
               "return UpdateMin(id);"):
    assert marker in nvdrv_sync_cpp, marker
for close in (nvdec_close, vic_close):
    assert close.index("host1x.StopDevice(") < close.index(
        "syncpoint_manager.CompleteSyncpoint(channel_syncpoint);")
for marker in (
    'set(_encore_h05_source',
    'core/hle/service/nvdrv/core/syncpoint_manager.cpp',
    'list(REMOVE_ITEM _encore_h05_sources "hle/service/nvdrv/core/syncpoint_manager.cpp")',
    'list(APPEND _encore_h05_sources "${_encore_h05_source}")',
):
    assert marker in active_cmake, marker
for owner in ("nvhost_nvdec.cpp", "nvhost_vic.cpp"):
    assert (
        f'"hle/service/nvdrv/devices/{owner}"' in active_cmake and
        f'"core/hle/service/nvdrv/devices/{owner}"' in active_cmake
    ), owner
assert "encore_select_active_existing_sources" not in active_cmake

# libounce gsvOpenSync: one living child per authenticated root.
syncpt_open=cpp.split("void IGraphicsSupervisor::OpenSyncptSession(HLERequestContext& ctx) {",1)[1].split("\n}",1)[0]
assert "std::weak_ptr<ServiceFrameworkBase> m_syncpt_session;" in hdr
assert "m_bootstrap.CurrentPhase() != GB::Phase::Ready" in syncpt_open
assert "!m_syncpt_session.expired()" in syncpt_open
assert syncpt_open.index("!m_syncpt_session.expired()") < syncpt_open.index("std::make_shared<INativeSyncptSession>")
assert syncpt_open.index("ctx.AddMoveObject(client);") < syncpt_open.index("m_syncpt_session = handler;")
assert "client->Close(system.Kernel());" in syncpt_open

# 1401 retains its exact TransferMemory through child teardown, while 1411
# reports only the live NVDRV donation (not the independent GSV bootstrap).
assert nvsrv.index("owner->Open(kernel);") < nvsrv.index("CreateMetadataSession(system, ctx, handler, &client)")
assert "transfer->Close(*owner_kernel);" in nvsrv
assert nvsrv.index("delete child;") < nvsrv.index("donated.reset();")
assert "m_nvsrv_transfer_memory_size = donated_size;" in nvsrv
usage=cpp.split("void IGraphicsSupervisor::QueryNvDrvTransferMemoryUsage(",1)[1].split("\n}",1)[0]
assert "packet[0] != 16 + 1411 || packet[1] != 0" in usage
assert "m_nvsrv_session.lock()" in usage and "!m_nvsrv_transfer_memory_size" in usage
assert "m_bootstrap_transfer_memory" not in usage
assert "static_cast<u32>(m_nvsrv_transfer_memory_size >> 32)" in usage
assert "{1411, &IGraphicsSupervisor::QueryNvDrvTransferMemoryUsage" in cpp

# Multi-title NS2 camera service: SDK 21 Star Fox expects a supported port
# with no attached device, not a fabricated connected camera (nxnative hle_sf.c).
# Keep the existing MKW camera admission and unsignaled COPY event intact.
camera = cpp.split("class INativeCameraSession final", 1)[1].split("\nIGraphicsSupervisor::IGraphicsSupervisor(", 1)[0]
for owner in (
    '{3, &INativeCameraSession::OpenCamera, "OpenCamera"}',
    '{4, &INativeCameraSession::FinalizeCamera, "FinalizeCamera"}',
    '{21, &INativeCameraSession::GetCameraEvent, "GetCameraEvent"}',
    '{29, &INativeCameraSession::QueryDeviceConnection, "QueryDeviceConnection"}',
    "rb.Push<u32>(0x7c4u);",
    "rb.PushCopyObjects(ctx, m_event->GetReadableEvent());",
):
    assert owner in camera, owner
assert "CheckImagePreference" not in camera
assert "m_event->Signal" not in camera
print("NS2_CAMERA_NO_DEVICE_SOURCE_PASS sdk21_query29=0x7c4 finalize4=success event21=copy")

# SDK 21 root camera cleanup: a GSV 603 is accepted only after a successful
# GSV 602 MOVE publication. The child kernel session retains its own lifetime.
assert '{603, &IGraphicsSupervisor::DestroyCameraContext, "DestroyCameraContext"}' in cpp
assert 'void DestroyCameraContext(HLERequestContext& ctx);' in hdr
assert 'u32 m_camera_contexts{};' in hdr
camera_open=cpp.split("void IGraphicsSupervisor::OpenCameraSession(HLERequestContext& ctx) {",1)[1].split("void IGraphicsSupervisor::DestroyCameraContext(",1)[0]
camera_root=cpp.split("void IGraphicsSupervisor::DestroyCameraContext(HLERequestContext& ctx) {",1)[1].split("void IGraphicsSupervisor::OpenChatSession(",1)[0]
assert camera_open.index("ctx.AddMoveObject(client);") < camera_open.index("++m_camera_contexts;")
for guard in ("packet[0] == 16 + 603 && packet[1] == 0", "if (m_camera_contexts != 0)",
              "--m_camera_contexts;", "Kernel::ResultInvalidState", "ResultSuccess"):
    assert guard in camera_root, guard
print("NS2_CAMERA_ROOT_FINALIZE_SOURCE_PASS cmd603=owned_after_602")

# Compile and execute the production TIPC decoder, not a mock. This
# fixture checks successful intervals, reverse order, saturation, malformed
# header/arity, and truncated packets without a PS5 native build.
import shutil as _shutil
import subprocess as _subprocess
import tempfile as _tempfile
_gpu_cc = _shutil.which("clang++") or _shutil.which("g++")
assert _gpu_cc, "A host C++20 compiler is required by the vendor gate"
_gpu_src = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <limits>
#include <span>
#include "core/hle/service/am/service/graphics_supervisor_protocol.h"
using Service::AM::GraphicsSupervisorProtocol::DecodeApplicationGpuScheduledSpan;
int main() {
    std::array<u32, 6> packet{27, 4, 100, 0, 250, 0};
    assert(DecodeApplicationGpuScheduledSpan(packet) == 150);
    packet[4] = 50;
    assert(DecodeApplicationGpuScheduledSpan(packet) == 0);
    packet[2] = 0;
    packet[4] = 0;
    packet[5] = 0x80000000U;
    assert(DecodeApplicationGpuScheduledSpan(packet) ==
           static_cast<u64>(std::numeric_limits<s64>::max()));
    packet[0] = 26;
    assert(!DecodeApplicationGpuScheduledSpan(packet));
    packet[0] = 27;
    packet[1] = 3;
    assert(!DecodeApplicationGpuScheduledSpan(packet));
    packet[1] = 4;
    assert(!DecodeApplicationGpuScheduledSpan(std::span<const u32>{packet.data(), 5}));
    packet = {27, 4, 0xffffffffU, 0xffffffffU, 0, 0};
    assert(DecodeApplicationGpuScheduledSpan(packet) == 0);
    using namespace Service::AM::GraphicsSupervisorProtocol;
    static_assert(Vi2SupportedRateBits == 1);
    static_assert(IsDefaultVi2DisplayQuery(123, 2, Vi2DefaultDisplayName, 107));
    static_assert(IsDefaultVi2DisplayQuery(370, 2, Vi2DefaultDisplayName, 354));
    static_assert(!IsDefaultVi2DisplayQuery(370, 1, Vi2DefaultDisplayName, 354));
    static_assert(!IsDefaultVi2DisplayQuery(370, 2, 0, 354));
    static_assert(IsDefaultVi2RefreshRateSelection(317, 6, Vi2DefaultDisplayName, 2));
    static_assert(IsDefaultVi2RefreshRateSelection(317, 6, Vi2DefaultDisplayName, 1ULL << 63));
    static_assert(!IsDefaultVi2RefreshRateSelection(317, 5, Vi2DefaultDisplayName, 2));
    static_assert(!IsDefaultVi2RefreshRateSelection(317, 6, Vi2DefaultDisplayName, 4));
}
"""
with _tempfile.TemporaryDirectory(prefix="eden-ns2-gpu-time-") as _dir:
    _source = Path(_dir) / "gpu_time.cpp"
    _output = Path(_dir) / "gpu_time"
    _source.write_text(_gpu_src)
    _compile = _subprocess.run(
        [_gpu_cc, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
         "-fsanitize=undefined", "-fno-sanitize-recover=all",
         "-I" + str(R / "encore-active/eden/src"),
         "-I" + str(R / "sources/eden/src"),
         str(_source), "-o", str(_output)],
        capture_output=True, text=True, timeout=70,
    )
    assert _compile.returncode == 0, _compile.stderr[-5000:]
    _run = _subprocess.run([str(_output)], capture_output=True, text=True, timeout=15)
    assert _run.returncode == 0, _run.stderr[-5000:]

# VI2 present ordering is generic: no title ID is allowed to select current
# vs previous-frame behavior. Current-frame waits escape only when the GPU
# scheduler proves a native semaphore is CPU-blocked; previous-frame wait
# then bounds the guest to one frame ahead.
_vi2 = cpp.split("class IVi2Session final", 1)[1].split(
    "class INativeChatGsvSession final", 1)[0]
for forbidden in (
    "DonkeyKongBananzaProgramId",
    "OcarinaOfTimeProgramId",
    "WaitForBananzaPresentFence",
):
    assert forbidden not in _vi2, forbidden
# Present word 8 is a flags field. Preserve the reviewed base value 3,
# accept only the upstream-proven vertical-origin bit 18, and carry it to
# BufferQueue as FlipV. Never regress to an exact p[8] == 3 gate.
assert "p[8]==3" not in _vi2
for marker in (
    "constexpr u32 PresentBaseFlags = 3;",
    "constexpr u32 PresentFlipVFlag = 1U << 18;",
    "(present_flags&~PresentFlipVFlag)==PresentBaseFlags",
    "android::BufferTransformFlags::FlipV",
    "input.transform =",
):
    assert marker in _vi2, marker

for marker in (
    "bool WaitForPresentFence(",
    "m_context.CreateEvent(\"nx2:vi2 present fence\")",
    "syncpoints.RegisterGuestAction(",
    "DeregisterGuestAction(",
    "std::chrono::milliseconds{3}",
    "std::chrono::seconds{4}",
    "system.GPU().HasCpuBlockedNativeChannels()",
    "Kernel::KSynchronizationObject::Wait(",
    "WaitForPresentFence(\n                                            fence, p[24], true)",
    "c->previous_present_fence_id",
    "c->previous_present_fence_value",
    "WaitForPresentFence(\n                                                c->previous_present_fence_id,",
):
    assert marker in _vi2, marker
# VI2 may register multiple independent clients. A stalled producer must not
# turn a different client's previous fence into a four-second TIPC wait.
_client = _vi2.split("struct Client {", 1)[1].split("\n    };", 1)[0]
assert "u32 previous_present_fence_id{~u32{0}};" in _client
assert "u32 previous_present_fence_value{};" in _client
assert "m_previous_present_fence_id" not in _vi2
assert ("c->previous_present_fence_value,\n"
        "                                                true));") in _vi2
assert ("c->previous_present_fence_value,\n"
        "                                                false));") not in _vi2
# A rejected allocation/attach/queue cannot become a predecessor fence.
_present = _vi2.split("    void Present(HLERequestContext& ctx) {", 1)[1].split(
    "    void Cancel(HLERequestContext& ctx) {", 1)[0]
assert _present.count("c->previous_present_fence_id = fence;") == 1
assert (_present.index("if(c->producer->QueueBuffer(idx,input,&output)==") <
        _present.index("c->available&=~(u64{1}<<slot);result=ResultSuccess;") <
        _present.index("c->previous_present_fence_id = fence;") <
        _present.index("c->producer->CancelBuffer(idx,input.fence);"))
assert "fence == ~u32{0} ? 0 : p[24];" in _present
assert "AttachBuffer(&idx,buffer,true)" in _present
# QueueBuffer rejects before its Free -> Queued transition on the producer:
# the external buffer is still DEQUEUED, so the exact-slot DetachBuffer
# must retire it instead of CancelBuffer stranding it in a Free slot.
_producer = (R / "encore-active/eden/src/core/hle/service/nvnflinger/"
             "buffer_queue_producer.cpp").read_text()
_queue = _producer.split("Status BufferQueueProducer::QueueBuffer(", 1)[1].split(
    "void BufferQueueProducer::CancelBuffer(", 1)[0]
assert _queue.count("return Status::NoError;") == 1
assert _queue.split("slots[slot].buffer_state = BufferState::Queued;", 1)[1].count(
    "return Status::") == 1
_detach = _producer.split("Status BufferQueueProducer::DetachBuffer(", 1)[1].split(
    "Status BufferQueueProducer::DetachNextBuffer(", 1)[0]
assert "slots[slot].buffer_state != BufferState::Dequeued" in _detach
assert "core->FreeBufferLocked(slot);" in _detach
assert (_present.index("if(c->producer->QueueBuffer(idx,input,&output)==") <
        _present.index("c->producer->DetachBuffer(idx)") <
        _present.index("c->producer->CancelBuffer(idx,input.fence);"))
assert _present.count("c->producer->DetachBuffer(idx)") == 1
assert "}else if(attached==android::Status::WouldBlock){" in _present
assert "result=Kernel::ResultBusy;" in _present
assert ".WaitGuest(" not in _vi2
assert _vi2.index("WaitForPresentFence(\n                                            fence, p[24], true)") < _vi2.index("if(!c->producer)")
assert _vi2.index("CancelPresentFenceWait();") < _vi2.index(
    "m_context.CloseEvent(m_present_wait_event)")
print("NS2_GENERIC_PRESENT_FENCE_SOURCE_PASS policy=gpu_producer_or_previous no_title_ids=1 deadline=4s")

print("NS2_GPU_TIME_TIPC11_HOST_PASS scheduled_interval=saturated reverse=zero malformed=rejected")
print("NS2_VI2_FIXED_RATE_CAPABILITY_HOST_PASS commands=107,301,354 supported=60Hz_SDR")


# Compile and execute the real selected 1101/1102 dispatcher with the actual
# production bootstrap and envelope decoder. The old one-shot/order-dependent
# handler must fail this test; malformed and pre-bootstrap packets still fail.
permission494_owner = "void IGraphicsSupervisor::CheckGpuPermission494(" + cpp.split(
    "void IGraphicsSupervisor::CheckGpuPermission494(", 1
)[1].split("\n}", 1)[0] + "\n}"
frame_owner = "void IGraphicsSupervisor::ConfigureGraphicsFrameContext(" + cpp.split(
    "void IGraphicsSupervisor::ConfigureGraphicsFrameContext(", 1)[1].split(
    "\n}\n\nvoid IGraphicsSupervisor::SetGraphicsFrameMode(", 1)[0] + "\n}"
frame_harness = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <mutex>
#include "core/hle/service/am/service/graphics_supervisor_bootstrap.h"
using u32=std::uint32_t;
struct Result {
    u32 raw{};
    bool IsSuccess() const { return raw==0; }
};
constexpr Result ResultSuccess{0};
namespace Kernel {
constexpr Result ResultInvalidCombination{1};
constexpr Result ResultInvalidState{2};
}
namespace Service::AM {
namespace GB=GraphicsSupervisorBootstrap;
struct HLERequestContext {
    std::array<u32,2> request{};
    u32 command{}, reply{0xffffffffu};
    u32 GetCommand() const { return command; }
    u32* CommandBuffer() { return request.data(); }
};
struct IGraphicsSupervisor {
    GB::State m_bootstrap{0xabc};
    std::mutex m_graphics_frame_mutex;
    bool m_graphics_frame_initialized{};
    void ConfigureGraphicsFrameContext(HLERequestContext& ctx);
    void CheckGpuPermission494(HLERequestContext& ctx);
};
}
namespace IPC {
inline constexpr std::size_t COMMAND_BUFFER_LENGTH=2;
struct ResponseBuilder {
    Service::AM::HLERequestContext& ctx;
    ResponseBuilder(Service::AM::HLERequestContext& c, u32) : ctx(c) {}
    void Push(u32 raw) { ctx.reply=raw; }
};
}
namespace Service::AM {
static Result TranslateBootstrap(GB::Status status) {
    return status == GB::Status::Success ? ResultSuccess :
        status == GB::Status::InvalidPacket ? Kernel::ResultInvalidCombination :
        Kernel::ResultInvalidState;
}
__REAL_FRAME_HANDLER__
__REAL_PERMISSION494_HANDLER__
}
int main() {
    using namespace Service::AM;
    IGraphicsSupervisor gsv;
    HLERequestContext ctx{{16+1102,0},1102};
    gsv.ConfigureGraphicsFrameContext(ctx);
    assert(ctx.reply==2 && !gsv.m_graphics_frame_initialized);
    ctx.command=494;
    ctx.request={16+494,0};
    ctx.reply=99;
    gsv.CheckGpuPermission494(ctx);
    assert(ctx.reply==2);
    const std::array<u32,16> bootstrap={
        0x14,0x8000000c,2,1,0xabc,0,7,0x80000000,0,0,0,0,0,0,0,0
    };
    assert(gsv.m_bootstrap.Initialize(bootstrap,true)==GB::Status::Success);
    // Restore the 1102 request after testing 494; this assertion checks
    // pre-Complete authorization, not a deliberately wrong command ID.
    ctx.command=1102;
    ctx.request={16+1102,0};
    ctx.reply=99;
    gsv.ConfigureGraphicsFrameContext(ctx);
    assert(ctx.reply==2 && !gsv.m_graphics_frame_initialized);
    const std::array<u32,2> complete{0x75,0};
    assert(gsv.m_bootstrap.Complete(complete)==GB::Status::Success);
    for (int i=0; i<3; ++i) {
        ctx.command=494;
        ctx.request={16+494,0};
        ctx.reply=99;
        gsv.CheckGpuPermission494(ctx);
        assert(ctx.reply==0);
    }
    ctx.request={16+494,1};
    ctx.reply=99;
    gsv.CheckGpuPermission494(ctx);
    assert(ctx.reply==1);
    ctx.command=801;
    ctx.request={16+801,0};
    ctx.reply=99;
    gsv.CheckGpuPermission494(ctx);
    assert(ctx.reply==1);
    // Opposite order, repeat and standard order all succeed.
    for (u32 cmd : {1102u,1102u,1101u,1101u,1102u}) {
        ctx.command=cmd;
        ctx.request={16+cmd,0};
        ctx.reply=99;
        gsv.ConfigureGraphicsFrameContext(ctx);
        assert(ctx.reply==0 && gsv.m_graphics_frame_initialized);
    }
    ctx.command=1101;
    ctx.request={16+1101,1};
    ctx.reply=99;
    gsv.ConfigureGraphicsFrameContext(ctx);
    assert(ctx.reply==1 && gsv.m_graphics_frame_initialized);
    ctx.command=1102;
    ctx.request={16+1101,0};
    ctx.reply=99;
    gsv.ConfigureGraphicsFrameContext(ctx);
    assert(ctx.reply==1 && gsv.m_graphics_frame_initialized);
    ctx.command=1103;
    ctx.request={16+1103,0};
    ctx.reply=99;
    gsv.ConfigureGraphicsFrameContext(ctx);
    assert(ctx.reply==1 && gsv.m_graphics_frame_initialized);
    // Execute the selected production GSV envelope decoder: SDK target
    // frame-rate modes must not fail the 1111 policy admission path.
    for (u32 mode : std::array<u32,7>{0,1,2,3,286,316,376}) {
        std::array<u32,3> pkt{16+1111,1,mode};
        auto setting=GraphicsSupervisorProtocol::DecodeGraphicsFrameSetting(pkt,1111);
        assert(setting && setting->command==1111 && setting->value==mode);
    }
    for (u32 invalid : std::array<u32,2>{4,0xffffffffu}) {
        std::array<u32,3> pkt{16+1111,1,invalid};
        assert(!GraphicsSupervisorProtocol::DecodeGraphicsFrameSetting(pkt,1111));
    }
    std::array<u32,3> malformed{16+1111,2,1};
    assert(!GraphicsSupervisorProtocol::DecodeGraphicsFrameSetting(malformed,1111));
    malformed={16+1111,1,1};
    assert(!GraphicsSupervisorProtocol::DecodeGraphicsFrameSetting(malformed,1112));
}
""".replace("__REAL_FRAME_HANDLER__",frame_owner).replace("__REAL_PERMISSION494_HANDLER__",permission494_owner)
compilers=list(dict.fromkeys(filter(None,(shutil.which("clang++"),shutil.which("g++")))))
assert compilers, "missing C++ compiler for real GraphicsFrame permission owner"
with tempfile.TemporaryDirectory(prefix="encore-ns2-gsv-frame-") as tmp:
    source=Path(tmp)/"graphics_frame.cpp"
    source.write_text(frame_harness)
    for compiler in compilers:
        binary=Path(tmp)/(Path(compiler).name+"-graphics-frame")
        subprocess.run([compiler,"-std=c++20","-Wall","-Wextra","-Werror",
                        "-O1","-fsanitize=undefined","-fno-sanitize-recover=all",
                        "-I",str(R/"encore-active/eden/src"),str(source),"-o",str(binary)],
                       check=True,timeout=60)
        subprocess.run([str(binary)],check=True,timeout=20)
print("NS2_GSV_FRAME_PERMISSION_REAL_CPP_PASS 494=repeat+preboot+malformed 1101=repeat 1102=unordered preboot=denied bad_ipc=denied 1111_modes=0..3+profiles invalid=rejected 1111_gate=preserved")
