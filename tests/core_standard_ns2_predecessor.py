# SPDX-License-Identifier: GPL-3.0-or-later
"""Reconstruct the exact pre-NS2 portable Core for historical lifetime proofs.

This is the same six-delta inversion sealed by the engine's
check-maintained-core-system.py. All source and predecessor blob hashes remain
mandatory; nothing from this helper is compiled into the guest runtime.
"""
import hashlib


def git_blob(text: str) -> str:
    raw = text.encode()
    return hashlib.sha1(b"blob " + str(len(raw)).encode() + b"\0" + raw).hexdigest()


def reverse_ns2_host_prekernel_port(current: str, ps5_owner: str) -> str:
    assert git_blob(current) == "2a2ed2d3dc674130e12f363da07d9656b322d12f", (
        "unreviewed active Linux Core::System source drift"
    )

    def undo(successor: str, predecessor: str, label: str) -> None:
        nonlocal current
        assert current.count(successor) == 1, ("NS2 host prekernel port drift", label)
        current = current.replace(successor, predecessor, 1)

    extra_includes = """#include <cstdio>
#include <functional>
#include "core/file_sys/card_image.h"
#include "core/file_sys/content_archive.h"
#include "core/file_sys/submission_package.h"
#include "core/file_sys/xts_archive.h"
#include "core/file_sys/program_metadata.h"
#include "core/loader/nca.h"
#include "core/loader/nro.h"
#include "core/loader/nx.h"
#include "core/loader/ns2_svc_trace.h"
#include "nup_v1_native_vfs.h"
#include "nup_v1_native_content.h"
"""
    undo(extra_includes, "", "reviewed includes")

    helper_begin = ps5_owner.index("[[nodiscard]] bool IsSwitch2LaunchProgram(")
    helper_end = ps5_owner.index("\n} // namespace", helper_begin)
    helper = ps5_owner[helper_begin:helper_end]
    assert len(helper) > 7000
    undo("\nnamespace {\n" + helper + "\n} // namespace\n\nstruct System::Impl {\n",
         "\nstruct System::Impl {\n", "full NPDM/XCI/NSP/NUP/NX classifier")

    load_signature = (
        "    SystemResultStatus Load(System& system, Frontend::EmuWindow& emu_window, "
        "const std::string& filepath, Service::AM::FrontendAppletParameters& params) {"
    )
    assert ps5_owner.count(load_signature) == 1
    load_begin = ps5_owner.index(load_signature)
    init = "        InitializeKernel(system);"
    load_end = ps5_owner.index(init, load_begin) + len(init)
    prologue = ps5_owner[load_begin:load_end]
    assert len(prologue) > 3000
    undo(prologue, load_signature + "\n" + init,
         "full pre-kernel generation/memory admission")

    restore_begin = ps5_owner.index("    void RestoreNs2MemoryLayout() {")
    restore_end = ps5_owner.index("    void ShutdownMainProcess() {", restore_begin)
    assert 400 < restore_end - restore_begin < 1200
    undo(ps5_owner[restore_begin:restore_end], "", "NS1 layout restoration method")
    undo("        kernel.Shutdown();\n"
         "        Eden::NS2::SvcTrace::ResetForTitle();\n"
         "        RestoreNs2MemoryLayout();\n"
         "        stop_event = {};",
         "        kernel.Shutdown();\n"
         "        stop_event = {};",
         "kernel teardown and restore")
    undo("    Settings::MemoryLayout ns2_previous_layout{Settings::MemoryLayout::Memory_4Gb};\n"
         "    bool ns2_previous_layout_global{true};\n"
         "    bool ns2_memory_layout_override{};\n",
         "", "previous layout state")

    assert git_blob(current) == "66044906df9d92e6152031478a2d8b4e52c23203", (
        "NS2 port did not reconstruct prior exact maintained Core::System"
    )
    return current

