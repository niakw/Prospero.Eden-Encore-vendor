#!/usr/bin/env python3
"""Prove the selected Maxwell3D state-only dispatch is semantically gated.

This compiles the REAL CallMethod body extracted from the active vendor C++.
It audits every side-effecting 3D/draw case against the existing executable
mask, then compares old and new dispatches over synthetic state/shadow writes.
This is a host mechanism proof, not a PS5 FPS or gameplay measurement.
"""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CPP = (ROOT / "encore-active/eden/src/video_core/engines/maxwell_3d.cpp").read_text()
DRAW = (ROOT / "encore-active/eden/src/video_core/engines/draw_manager.cpp").read_text()

def section(text: str, begin: str, end: str) -> str:
    assert text.count(begin) == 1, (begin, text.count(begin))
    at = text.index(begin)
    stop = text.index(end, at + len(begin))
    return text[at:stop]

def cases(text: str) -> set[str]:
    # The final case colon is distinct from C++ scope operators (RootTables::).
    # Accept both bare case labels and labels opening a block on that line.
    matches = re.findall(
        r"^\s*case\s+(.+)\s*:\s*(?:\{\s*)?(?://[^\n]*)?$",
        text, re.MULTILINE)
    return {match.strip() for match in matches}

mask = section(CPP, "bool Maxwell3D::IsMethodExecutable(", "void Maxwell3D::ProcessMacro(")
handler = section(CPP, "void Maxwell3D::ProcessMethodCall(", "void Maxwell3D::CallMacroMethod(")
draw = section(DRAW, "void Maxwell3D::DrawManager::ProcessMethodCall(",
               "void Maxwell3D::DrawManager::Clear(")
actual = section(CPP, "void Maxwell3D::CallMethod(", "void Maxwell3D::CallMultiMethod(")

known = cases(mask)
handled = cases(handler) | cases(draw)
missing = handled - known
assert not missing, f"Executable mask silently skips handlers: {sorted(missing)}"
assert len(handled) >= 57, f"Handler inventory truncated: {len(handled)}"
assert known - handled == {"MAXWELL3D_REG_INDEX(topology_override)"}, (
    "Unexpected extraneous executable-mask entries", known - handled)
assert "execution_mask.reset();" in CPP
assert "execution_mask[i] = IsMethodExecutable(u32(i));" in CPP
assert "if (method >= MacroRegistersStart)" in mask
assert "default:\n        draw_manager.ProcessMethodCall(*this, method, argument);" in handler
assert "default:\n        break;" in draw

old = "    ProcessMethodCall(method, argument, method_argument, is_last_call);\n"
gated = (
    "    if (execution_mask[method]) {\n"
    "        ProcessMethodCall(method, argument, method_argument, is_last_call);\n"
    "    }\n"
)
assert actual.count(gated) == 1, "CallMethod must skip only state-only dispatch"
assert actual.index("ProcessShadowRam(method, method_argument)") < actual.index(
    "ProcessDirtyRegisters(method, argument)") < actual.index(gated)
assert "if (method >= MacroRegistersStart)" in actual
assert "ASSERT(method < Regs::NUM_REGS" in actual
assert "NativeVertexSize" in section(CPP, "void Maxwell3D::ProcessDirtyRegisters(",
                                    "void Maxwell3D::ProcessMethodCall(")

harness = r"""
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <tuple>
#include <vector>
using u32 = std::uint32_t;
namespace Core { struct System {}; }
#define ASSERT(condition) assert((condition))
namespace Tegra::Engines {
constexpr u32 MacroRegistersStart = 0xE00;
class Maxwell3D {
public:
    struct Regs { static constexpr std::size_t NUM_REGS = 0xE00; };
    std::array<bool,0xE00> execution_mask{};
    std::array<u32,0xE00> regs{}, shadow{}, dirty{};
    std::vector<std::tuple<u32,u32,u32,bool>> executable_calls;
    u32 executing_macro = 0;
    int shadow_mode = 0;
    std::size_t dispatch_calls = 0;
    std::size_t macro_calls = 0;
    u32 ProcessShadowRam(u32 method,u32 value) {
        if (shadow_mode == 1) return shadow[method] = value;
        if (shadow_mode == 2) return shadow[method];
        return value;
    }
    void ProcessDirtyRegisters(u32 method,u32 value) {
        regs[method] = value;
        ++dirty[method];
    }
    void ProcessMethodCall(u32 method,u32 value,u32 raw,bool last) {
        ++dispatch_calls;
        if (execution_mask[method])
            executable_calls.emplace_back(method,value,raw,last);
    }
    void ProcessMacro(Core::System&,u32,const u32*,std::size_t,bool) {
        ++macro_calls;
    }
    void CallMethod(Core::System&,u32,u32,bool);
};
__REAL_CALL_METHOD__
} // namespace Tegra::Engines

int main() {
    using M = Tegra::Engines::Maxwell3D;
    Core::System system;
    std::size_t total_skipped = 0;
    for (int mode = 0; mode < 3; ++mode) {
        M optimized, legacy;
        optimized.shadow_mode = legacy.shadow_mode = mode;
        for (u32 m = 0; m < 0xE00; ++m) {
            // Representative synthetic executable and non-executable slots.
            // Source-case completeness above independently audits real slots.
            optimized.execution_mask[m] = legacy.execution_mask[m] =
                (m % 83u == 0u) || m == 0x101u;
            optimized.shadow[m] = legacy.shadow[m] = m * 17u;
        }
        auto legacy_write = [&](u32 method,u32 value,bool last) {
            if (method >= 0xE00) {
                legacy.ProcessMacro(system,method,&value,1,last);
                return;
            }
            const u32 resolved = legacy.ProcessShadowRam(method,value);
            legacy.ProcessDirtyRegisters(method,resolved);
            legacy.ProcessMethodCall(method,resolved,value,last);
        };
        for (u32 i = 0; i < 65536u; ++i) {
            const u32 method = (i % 257u == 0u) ? 0xE00u
                : ((i * 2654435761u) >> 9u) % 0xE00u;
            const u32 value = i * 2246822519u + 11u;
            const bool last = (i % 3u) == 0u;
            optimized.CallMethod(system,method,value,last);
            legacy_write(method,value,last);
        }
        assert(optimized.regs == legacy.regs);
        assert(optimized.shadow == legacy.shadow);
        assert(optimized.dirty == legacy.dirty);
        assert(optimized.executable_calls == legacy.executable_calls);
        assert(optimized.macro_calls == legacy.macro_calls);
        assert(optimized.dispatch_calls < legacy.dispatch_calls);
        total_skipped += legacy.dispatch_calls - optimized.dispatch_calls;
    }
    assert(total_skipped > 180000u);
    std::printf("MAXWELL_STATE_DISPATCH_PASS synthetic_skipped=%zu modes=3\n",
                total_skipped);
}
"""

def build_and_run(cxx: str, flags: list[str], method: str, should_pass: bool) -> None:
    rendered = harness.replace("__REAL_CALL_METHOD__", method)
    with tempfile.TemporaryDirectory() as d:
        src = Path(d) / "probe.cpp"
        exe = Path(d) / "probe"
        src.write_text(rendered)
        build = subprocess.run(
            [cxx, "-std=c++20", *flags, "-fno-sanitize-recover=all",
             str(src), "-o", str(exe)], text=True,
            capture_output=True, timeout=100)
        assert build.returncode == 0, (cxx, flags, build.stderr[-3000:])
        result = subprocess.run([str(exe)], text=True, capture_output=True,
                                timeout=25)
        if should_pass:
            assert result.returncode == 0, (cxx, result.stderr[-2500:])
            assert "MAXWELL_STATE_DISPATCH_PASS" in result.stdout
        else:
            assert result.returncode != 0, "Ungated legacy mutant falsely passed"

for cxx in ("g++", "clang++"):
    assert shutil.which(cxx), f"{cxx} is required for the host witness"
    for opts in (["-O0", "-fsanitize=undefined"],
                 ["-O2", "-fsanitize=undefined"]):
        build_and_run(cxx, opts, actual, True)
# The previous ungated source must fail the exact execution oracle.
ungated = actual.replace(gated, old)
assert ungated != actual
build_and_run("clang++", ["-O2", "-fsanitize=undefined"], ungated, False)
print(f"MAXWELL_STATE_MASK_AUDIT_PASS handlers={len(handled)} mask_cases={len(known)}"
      " source=active old_mutant=DETECTED PS5_GAMEPLAY=NOT_TESTED")
