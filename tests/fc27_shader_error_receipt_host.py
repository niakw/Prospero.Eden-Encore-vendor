#!/usr/bin/env python3
"""Source-extracted FC27 shader-failure receipt: bounded per PipelineCache, not process-wide.

Host evidence only. Tests the exact selected C++ diagnostic function, not
fabricated shader output, and never claims a PS5 rendering or FPS fix.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OWNER = ROOT / "encore-active/eden/src/video_core/renderer_vulkan"
source = (OWNER / "vk_pipeline_cache_cost.cpp").read_text()
header = (OWNER / "vk_pipeline_cache.h").read_text()
start = source.index("void ReportNativeShaderException(")
end = source.index("\n#endif", start)
function = source[start:end]
assert "std::atomic<unsigned> shader_error_receipts{};" in header
assert "std::atomic<unsigned>& reported" in function
assert "static std::atomic<unsigned> reported" not in function
assert "reported.fetch_add(1, std::memory_order_relaxed) >= 128" in function
assert source.count('ReportNativeShaderException(shader_error_receipts, "graphics", key.Hash(), exception);') == 1
assert source.count('ReportNativeShaderException(shader_error_receipts, "compute", key.Hash(), exception);') == 1

cpp = r"""
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <stdexcept>
#include <thread>
#include <vector>
using u64 = std::uint64_t;
namespace Eden::Performance {
inline std::atomic<bool> detailed_gpu_profile{false};
}
namespace Vulkan {
namespace {
""" + function + r"""
}
} // namespace Vulkan
using Vulkan::ReportNativeShaderException;
int main() {
    std::atomic<unsigned> first{}, next{}, concurrent{};
    const std::runtime_error err{"Cyclic bindless handle expression is not implemented"};
    // Quiet PS5 must neither print nor exhaust this diagnostic quota.
    ReportNativeShaderException(first, "quiet", 1, err);
    assert(first.load() == 0);
    Eden::Performance::detailed_gpu_profile.store(true);
    // A real FC27 snapshot has 55 failed unique graphics keys plus compute
    // and retries; all initial rejects should be recorded within 128.
    for (unsigned i = 0; i < 200; ++i)
        ReportNativeShaderException(first, "first", i, err);
    assert(first.load() == 200);
    // A new PipelineCache instance, same process, gets a fresh 128 budget.
    for (unsigned i = 0; i < 8; ++i)
        ReportNativeShaderException(next, "next", i, err);
    assert(next.load() == 8);
    // Diagnostic output may run from parallel shader workers. One budget
    // must admit exactly 128 calls, not exceed its cap under contention.
    std::vector<std::thread> workers;
    for (unsigned worker = 0; worker < 8; ++worker)
        workers.emplace_back([&, worker] {
            for (unsigned i = 0; i < 20; ++i)
                ReportNativeShaderException(concurrent, "concurrent", worker * 20 + i, err);
        });
    for (auto& worker : workers) worker.join();
    assert(concurrent.load() == 160);
}
"""
compilers = [name for name in ("clang++", "g++") if shutil.which(name)]
assert len(compilers) == 2, "Both Clang and GCC required by the vendor CI"
with tempfile.TemporaryDirectory(prefix="fc27-error-receipt-") as directory:
    path = Path(directory)
    source_path = path / "receipt.cpp"
    source_path.write_text(cpp)
    for cc in compilers:
        binary = path / ("receipt-" + cc.replace("+", "p"))
        result = subprocess.run(
            [cc, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
             "-pedantic", "-pthread", "-fsanitize=undefined",
             "-fno-sanitize-recover=all", str(source_path), "-o", str(binary)],
            capture_output=True, text=True, timeout=50)
        assert result.returncode == 0, (cc, result.stderr[-3500:])
        run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=20)
        assert run.returncode == 0, (cc, run.stderr[-2500:])
        kinds = [line.split("kind=", 1)[1].split(" ", 1)[0]
                 for line in run.stdout.splitlines()
                 if line.startswith("EDEN_VULKAN_SHADER_REJECT ")]
        assert len(kinds) == 264, (cc, len(kinds))
        assert kinds.count("first") == 128, (cc, "first", kinds.count("first"))
        assert kinds.count("next") == 8, (cc, "next", kinds.count("next"))
        assert kinds.count("concurrent") == 128, (cc, "concurrent",
                                                  kinds.count("concurrent"))
        assert kinds.count("quiet") == 0
print("FC27_SHADER_ERROR_RECEIPT_PASS per_cache=1 limit=128 quiet=0 "
      "threads=8 concurrent=128 clang=1 gcc=1 ubsan=1 PS5=NOT_TESTED")
