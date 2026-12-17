#!/usr/bin/env python3
"""Release Detailed-Logging NPad Plus handoff witness.

The shipping NPad owner must stay byte-derivable from the previously reviewed
FC27 source plus the detailed logging block and exact guarded host HID probes.
No PS5 button mapping, sampling cadence, IPC or shared-memory writes may change unnoticed.
"""
from pathlib import Path
import hashlib

R=Path(__file__).resolve().parents[1]
P=R/"encore-active/eden/src/hid_core/resources/npad/npad.cpp"
text=P.read_text()
old_includes="#include <algorithm>\n#include <array>\n#include <cstring>\n"
new_includes="#include <algorithm>\n#include <array>\n#include <atomic>\n#include <chrono>\n#include <cstdio>\n#include <cstring>\n"
helper="#include \"hid_core/resources/shared_memory_format.h\"\n\n#ifdef PS5_NATIVE\nextern \"C\" bool eden_native_detailed_logging() noexcept __attribute__((weak));\n#endif\n\nnamespace Service::HID {\nnamespace {\n[[nodiscard]] bool EdenDetailedNpadLogging() noexcept {\n#ifdef PS5_NATIVE\n    return eden_native_detailed_logging && eden_native_detailed_logging();\n#else\n    return false;\n#endif\n}\n} // namespace\n"
block="                if (EdenDetailedNpadLogging()) {\n                    // Diagnostic only: the event reached emulated HID shared memory.\n                    // It does not prove that the guest application consumed this sample.\n                    static std::atomic<unsigned long long> eden_fullkey_writes{0};\n                    static std::atomic<unsigned long long> eden_fullkey_plus_edges{0};\n                    static std::atomic<bool> eden_fullkey_last_plus{false};\n                    const bool eden_plus_now = static_cast<bool>(pad_state.npad_buttons.plus);\n                    const bool eden_plus_before = eden_fullkey_last_plus.exchange(\n                        eden_plus_now, std::memory_order_relaxed);\n                    const auto eden_writes =\n                        eden_fullkey_writes.fetch_add(1, std::memory_order_relaxed) + 1;\n                    if (eden_plus_now && !eden_plus_before) {\n                        const auto eden_edges =\n                            eden_fullkey_plus_edges.fetch_add(1, std::memory_order_relaxed) + 1;\n                        if (eden_edges <= 64) {\n                            const auto eden_mono_ns =\n                                std::chrono::duration_cast<std::chrono::nanoseconds>(\n                                    std::chrono::steady_clock::now().time_since_epoch()).count();\n                            std::fprintf(\n                                stderr,\n                                \"EDEN_NPAD_PLUS_LIFO edges=%llu writes=%llu sample=%llu \"\n                                \"aruid=%llu mono_ns=%lld\\n\",\n                                eden_edges, eden_writes,\n                                static_cast<unsigned long long>(pad_state.sampling_number),\n                                static_cast<unsigned long long>(aruid),\n                                static_cast<long long>(eden_mono_ns));\n                        }\n                    }\n                    if ((eden_writes % 1500) == 0) {\n                        std::fprintf(\n                            stderr,\n                            \"EDEN_NPAD_PROGRESS fullkey_writes=%llu plus_edges=%llu\\n\",\n                            eden_writes,\n                            eden_fullkey_plus_edges.load(std::memory_order_relaxed));\n                    }\n                }\n"

assert 'eden_native_detailed_logging() noexcept __attribute__((weak))' in text
assert 'return eden_native_detailed_logging && eden_native_detailed_logging();' in text
assert text.count('EDEN_NPAD_PLUS_LIFO edges=%llu') == 1
assert text.count('EDEN_NPAD_PROGRESS fullkey_writes=%llu') == 1
assert text.count('std::chrono::steady_clock::now()') == 1
assert text.count('npad->fullkey_lifo.WriteNextEntry(pad_state);') == 2
assert 'eden_edges <= 64' in text
assert 'sample=%llu' in text and 'mono_ns=%lld' in text

# Exact reverse to the previously reviewed production blob.
prior=text
assert prior.count(block)==1
prior=prior.replace(block,"",1)
assert prior.count(helper)==1
prior=prior.replace(helper,"#include \"hid_core/resources/shared_memory_format.h\"\n\nnamespace Service::HID {\n",1)
# Linux-only HID publication observation was added after the original FC27
# reviewed owner. Reverse exact guarded blocks as well; do not broaden the
# matching ranges or permit an unreviewed sampling/write change.
host_state="#ifndef PS5_NATIVE\n    // All published applet/controller entries, not just the first one\n    // sampled by the slow periodic NPad watchdog below.\n    u64 eden_host_published_buttons = 0;\n#endif\n"
host_publish="#ifndef PS5_NATIVE\n            eden_host_published_buttons |= static_cast<u64>(pad_state.npad_buttons.raw);\n#endif\n"
host_probe="#ifndef PS5_NATIVE\n    // A 250 ms button press is invisible to the 2.4 s watchdog sample.\n    // Report ONLY the first four real nonzero rising edges written to\n    // guest HID shared memory, and ONLY during the opt-in host stimulus.\n    // The sample originates after WriteNextEntry, not from mock PadRead.\n    static const bool host_pad_probe = [] {\n        const char* const value = std::getenv(\"EDEN_HOST_PAD_STIMULUS\");\n        // Both bounded Linux PadRead schedules use the same real guest\n        // NPad publication path. The post-title schedule must retain\n        // its HID edge receipts; PS5_NATIVE never compiles this witness.\n        return value &&\n               (std::strcmp(value, \"confirm\") == 0 ||\n                std::strcmp(value, \"confirm-late\") == 0);\n    }();\n    if (host_pad_probe) {\n        static std::atomic<u64> previous_buttons{0};\n        static std::atomic<u32> emitted_edges{0};\n        const u64 prior = previous_buttons.exchange(eden_host_published_buttons,\n                                                     std::memory_order_relaxed);\n        const u64 rising = eden_host_published_buttons & ~prior;\n        if (rising && emitted_edges.fetch_add(1, std::memory_order_relaxed) < 4) {\n            LOG_INFO(Service_HID,\n                     \"EDEN_HOST_GUEST_HID_EDGE buttons={:016X} rising={:016X} sample={} wrote={}\",\n                     eden_host_published_buttons, rising, eden_watchdog_sample,\n                     eden_watchdog_wrote);\n        }\n    }\n#endif\n"
# Restore precisely the opt-in fifth-edge Linux diagnostic from vendor 825fb9bc.
# This is an audit copy only: the native HID implementation and its four-edge
# default stay untouched. Check every byte of the new form BEFORE reversing it
# into the old source hash, rather than weakening the historical assertion.
five_probe = """        // The separate, bounded five-confirmation original-race witness
        // needs its fifth guest edge. Every prior/production profile still
        // emits the same four receipts, and PS5_NATIVE never compiles this.
        static const bool five_confirmations = [] {
            const char* const mode = std::getenv("EDEN_HOST_PAD_GAMEPLAY");
            return mode && std::strcmp(mode, "menu-five") == 0;
        }();
"""
five_scope_original = "    if (host_pad_probe) {\n        static std::atomic<u64> previous_buttons{0};\n"
five_scope_new = "    if (host_pad_probe) {\n" + five_probe + "        static std::atomic<u64> previous_buttons{0};\n"
five_count_original = "        if (rising && emitted_edges.fetch_add(1, std::memory_order_relaxed) < 4) {\n"
five_count_new = (
    "        if (rising && emitted_edges.fetch_add(1, std::memory_order_relaxed) <\n"
    "                          (five_confirmations ? 5U : 4U)) {\n"
)
assert host_probe.count(five_scope_original) == 1
assert host_probe.count(five_count_original) == 1
host_probe_five = host_probe.replace(five_scope_original, five_scope_new, 1)
host_probe_five = host_probe_five.replace(five_count_original, five_count_new, 1)
assert text.count(host_probe_five) == 1
assert text.count(host_probe) == 0
assert text.index(host_publish) > text.index("npad->system_ext_lifo.WriteNextEntry(libnx_state);")
assert text.index(host_probe_five) > text.index("press_state |= static_cast<u64>(pad_state.npad_buttons.raw);")
assert prior.count(host_probe_five) == 1
prior = prior.replace(host_probe_five, host_probe, 1)
# The remaining unchanged rollback checks and final old Git blob still apply.
for host_block in (host_state, host_publish, host_probe):
    assert prior.count(host_block)==1
    prior=prior.replace(host_block,"",1)
assert prior.count("#include <cstdlib>\n")==1
prior=prior.replace("#include <cstdlib>\n","",1)
assert prior.count(new_includes)==1
prior=prior.replace(new_includes,old_includes,1)
raw=prior.encode()
blob=hashlib.sha1(b"blob "+str(len(raw)).encode()+b"\0"+raw).hexdigest()
# Canonical NS1 convergence adds reviewed NPad resource/interface queries and\n# SetAppletResourceUserId outside this diagnostic block. The release logging\n# layer must still reverse exactly to that functional owner.\nassert blob=="f57c8eb2d6bc73d1419496126462be50dc79949f",blob\nprint("FC27_RELEASE_NPAD_DETAILED_SOURCE_PASS plus=edge_only cap=64 quiet=zero_clock functional_blob=f57c8eb2")
