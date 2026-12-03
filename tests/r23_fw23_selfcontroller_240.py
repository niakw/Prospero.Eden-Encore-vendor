#!/usr/bin/env python3
"""Exact maintained NS2/HLE SelfController FW23 cmd 240 source parity (no PS5 link)."""
from pathlib import Path
import hashlib
r=Path(__file__).resolve().parents[1]/"encore-active"
file=r/"eden/src/core/hle/service/am/service/self_controller.cpp"
header=r/"eden/src/core/hle/service/am/service/self_controller.h"
s=file.read_text()
h=header.read_text()
old='        {230, D<&ISelfController::Unknown230>, "Unknown230"},'
new=old+'\n        {240, D<&ISelfController::Unknown240>, "Unknown240"},'
body='Result ISelfController::Unknown240(u32 in_val) {\n    LOG_WARNING(Service_AM, "(STUBBED) called, in_val={}", in_val);\n\n    R_SUCCEED();\n}\n\n'
assert s.count(new)==1 and s.count(body)==1
ns2_240x = (
    '        {2400, &ISelfController::StubReplyZeroedNx2, "Unknown2400"},\\n'
    '        {2401, &ISelfController::StubReplyZeroedNx2, "Unknown2401"},\\n'
    '        {2402, &ISelfController::StubReplyZeroedNx2, "Unknown2402"},'
)
ns2_240x = ns2_240x.replace('\\n', '\n')
# Lichii currently sends a 32-word, zero-filled success reply, not a bare
# success header. Keep only this documented family and retain typed cmd 240.
stub_body = s.split('void ISelfController::StubReplyZeroedNx2(HLERequestContext& ctx) {', 1)[1].split(
    '\n}\n\n// NS2-only command 2000:', 1)[0]
assert s.count(ns2_240x)==1
assert s.index(ns2_240x) > s.index('{2000, &ISelfController::GetGraphicsSupervisor')
assert 'IPC::ResponseBuilder rb{ctx, 2 + ZeroWords};' in stub_body
assert 'rb.Push(ResultSuccess.raw);' in stub_body
assert 'for (u32 i = 0; i < ZeroWords; ++i)' in stub_body
assert 'rb.Push<u32>(0);' in stub_body
assert 'constexpr u32 ZeroWords = 32;' in stub_body
assert h.count("Result Unknown240(u32 in_val);")==1
assert s.count('{2000, &ISelfController::GetGraphicsSupervisor')==1
# NS2 SelfController cmd 2000 is the gateway to all GSV GPU sessions.
# Failures before/after KSession registration must return an IPC error and
# retire BOTH original endpoints instead of leaking the guest session quota.
entry=s.split("void ISelfController::GetGraphicsSupervisor(HLERequestContext& ctx) {",1)[1].split(
    "\n}\n\nResult ISelfController::Exit()",1)[0]
for token in ("std::make_shared<IGraphicsSupervisor>", "std::make_shared<SessionRequestManager>",
              "catch (const std::bad_alloc&)", "SCOPE_EXIT {",
              "session->GetClientSession().Close(kernel);",
              "session->GetServerSession().Close(kernel);",
              "transferred_to_server = true;",
              "ctx.AddCopyObject", "rb.PushCopyObjects(ctx, m_graphics_supervisor_session);"):
    if token == "ctx.AddCopyObject": continue
    assert token in entry, token
assert entry.index("std::make_shared<IGraphicsSupervisor>") < entry.index(
    "Kernel::KSession::Create(kernel)")
assert entry.index("std::make_shared<SessionRequestManager>") < entry.index(
    "reservation.Commit();")
assert entry.index("SCOPE_EXIT {") < entry.index(
    "server.RegisterSession(") < entry.index(
    "transferred_to_server = true;") < entry.index(
    "m_graphics_supervisor_session = &session->GetClientSession();")
assert entry.count("catch (const std::bad_alloc&)") == 2
assert entry.count("IPC::ResponseBuilder rb{ctx, 2, 1};") == 1
assert entry.count("rb.PushCopyObjects(ctx, m_graphics_supervisor_session);") == 1
assert entry.count("rb.Push(RootBusy.raw);") == 2
assert "constexpr Result RootBusy{0x280f3};" in entry
assert entry.index("GetReferenceCount() != 1") < entry.index("retired->Close(kernel);") < entry.index("!m_graphics_supervisor_lifetime.expired()") < entry.index("std::make_shared<IGraphicsSupervisor>")
assert "lifetime = handler->GetLifetimeToken();" in entry
assert "m_graphics_supervisor_lifetime = std::move(lifetime);" in entry
assert "std::weak_ptr<void> m_graphics_supervisor_lifetime;" in h
gsv_header = (file.parent / "graphics_supervisor.h").read_text()
assert "GetLifetimeToken() const { return m_lifetime_token; }" in gsv_header
assert gsv_header.index("m_lifetime_token{") < gsv_header.index("Kernel::KProcess* const m_process;")
assert '#include "common/scope_exit.h"' in s and "#include <new>" in s

# Review the current Lichii command table, then reverse its exact entries
# on an audit-only copy so the original R23 #240 handler stays pinned.
import re
legacy = s
added = (22, 23, 24, 73, 200, 210, 211, 220, 221, 2100, 2200, 2300)
for command in added:
    regex = re.compile(r'^        \{' + str(command) +
                       r', &ISelfController::StubReplyZeroed, "Unknown' +
                       str(command) + r'"\},\n', re.M)
    legacy, count = regex.subn('', legacy)
    assert count == 1, ('new cmd', command, count)
zeroed = (17, 18, 20, 21, 45, 46, 64, 66, 70, 71, 80, 110)
for command in zeroed:
    regex = re.compile(r'(\{' + str(command) +
                       r', )&ISelfController::StubReplyZeroed(, "[^"]+"\})')
    legacy, count = regex.subn(r'\1nullptr\2', legacy)
    assert count == 1, ('former null', command, count)
legacy, count = re.subn(
    r'(\{1000, )&ISelfController::StubReplyInterface(, "GetDebugStorageChannel"\})',
    r'\1nullptr\2', legacy)
assert count == 1, ('former null', 1000, count)

new_method = '// Lichii currently uses StubReplyZeroed for these Switch 2 commands.\\n'
new_method = new_method.replace('\\n', '\n')
start = legacy.index(new_method)
stop = legacy.index('// NS2-only command 2000:', start)
assert start < stop
previous = legacy.replace(legacy[start:stop], '', 1).replace(
    '\n'+ns2_240x, '\n        {2400, D<&ISelfController::Unknown240>, "Unknown2400"}, // NS2 u32 input, no output', 1)
original=previous.replace(
    '\n        {2400, D<&ISelfController::Unknown240>, "Unknown2400"}, // NS2 u32 input, no output',
    '',1).replace(new,old,1).replace(body,"",1)
# Reverse only the Linux graph-selection delta before checking historical provenance.
assert original.count("#if defined(PS5_NATIVE) || defined(EDEN_HOST_GSV)") == 1
original=original.replace("#if defined(PS5_NATIVE) || defined(EDEN_HOST_GSV)", "#ifdef PS5_NATIVE", 1)
# Reverse the exact runtime lifetime correction only on the historical audit copy.
old_reopen = "    if (m_graphics_supervisor_session) {\n        IPC::ResponseBuilder rb{ctx, 2, 1};\n        rb.Push(ResultSuccess.raw);\n        rb.PushCopyObjects(ctx, m_graphics_supervisor_session);\n        return;\n    }"
new_reopen = "    // libounce gsv.c retries AM 2000 with 0x280f3 while the old root closes.\n    // The creator reference is needed for the COPY reply, but must not keep\n    // a closed guest root permanently initialized. Service dispatch holds\n    // the SelfController lock throughout this check and reply publication.\n    constexpr Result RootBusy{0x280f3};\n    if (m_graphics_supervisor_session) {\n        if (m_graphics_supervisor_session->GetReferenceCount() != 1 &&\n            !m_graphics_supervisor_session->GetParent()->IsServerClosed()) {\n            IPC::ResponseBuilder rb{ctx, 2};\n            rb.Push(RootBusy.raw);\n            return;\n        }\n        auto* retired = m_graphics_supervisor_session;\n        m_graphics_supervisor_session = nullptr;\n        retired->Close(kernel);\n    }\n    // ServerManager destroys the handler asynchronously. Child interfaces\n    // may also retain it. Wait for actual resource retirement; never reset\n    // a live GSV state or admit another root over its resources.\n    if (!m_graphics_supervisor_lifetime.expired()) {\n        IPC::ResponseBuilder rb{ctx, 2};\n        rb.Push(RootBusy.raw);\n        return;\n    }"
assert original.count(new_reopen) == 1
original = original.replace(new_reopen, old_reopen, 1)
for added_line in ("    std::weak_ptr<void> lifetime;\n",
                   "        lifetime = handler->GetLifetimeToken();\n",
                   "    m_graphics_supervisor_lifetime = std::move(lifetime);\n"):
    assert original.count(added_line) == 1
    original = original.replace(added_line, "", 1)
data=original.encode()
sha=hashlib.sha1(b"blob "+str(len(data)).encode()+bytes([0])+data).hexdigest()
assert sha=="09c510db1b30362fabff4bf06ff4a3d38fa118fe",sha
assert "Result ISelfController::Unknown240" not in original
print("R23_FW23_SELECTED_SELF_CONTROLLER_240_SOURCE_PASS graphics_supervisor_preserved=1")
