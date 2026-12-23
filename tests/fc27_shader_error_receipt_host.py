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


# Compile the production failed-NS1 replay admission and filesystem code,
# independently of the shader rejection receipt fixture above. Fake
# environments stand in only for storage; the exact helper is extracted
# unchanged from the selected Vulkan C++ translation unit.
helper_start = source.index("template <typename Environments>\nbool SaveFailedNs1ShaderEnvironmentReplay(")
helper_end = source.index("\n#endif", helper_start)
save_helper = source[helper_start:helper_end]
assert save_helper.count("SerializePipeline(key, env_ptrs, staging, cache_version);") == 1
assert save_helper.count("GenericEnvironment::CanBeSerialized") == 1
assert "rejected_after > 16" in save_helper
assert "std::filesystem::rename(staging, output, error)" in save_helper
assert "std::filesystem::remove(staging, cleanup_error)" in save_helper
assert source.count("SaveFailedNs1ShaderEnvironmentReplay(") == 2
assert source.count("const unsigned shader_rejections_before =") == 1
assert source.count("const unsigned shader_rejections_after =") == 1
assert source.count("if (!pipeline &&\n        ::Eden::Performance::detailed_gpu_profile.load") == 1

replay_cpp = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <span>
#include <string>
#include <vector>
using u32 = std::uint32_t;
using u64 = std::uint64_t;
namespace Maxwell { constexpr size_t MaxShaderProgram = 6; }
namespace boost::container {
    template <class T, size_t N> using static_vector = std::vector<T>;
}
namespace fmt {
    std::string format(const char*, u64 hash) {
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), "ns1_failed_shader_%016llx.bin",
                      static_cast<unsigned long long>(hash));
        return buf;
    }
}
namespace Vulkan {
struct GraphicsPipelineCacheKey {
    std::array<u64, Maxwell::MaxShaderProgram> unique_hashes{};
    u64 Hash() const { return unique_hashes[1] ^ unique_hashes[2]; }
};
struct GenericEnvironment {
    bool serializable{true};
    bool CanBeSerialized() const { return serializable; }
};
struct Environments {
    std::array<GenericEnvironment, Maxwell::MaxShaderProgram> envs{};
};
bool oversize{}, interrupt{};
template <typename Key, typename Envs>
void SerializePipeline(const Key& key, const Envs& envs,
                       const std::filesystem::path& path, u32 version) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    assert(out && !envs.empty());
    out.write(reinterpret_cast<const char*>(&version), sizeof(version));
    for (const auto* env : envs) assert(env->serializable);
    out.write(reinterpret_cast<const char*>(&key), sizeof(key));
    std::array<char,128> bytes{};
    out.write(bytes.data(), bytes.size());
    out.close();
    if (interrupt) throw std::runtime_error("diagnostic failed");
    if (oversize) std::filesystem::resize_file(path, std::uintmax_t{17} << 20);
}
""" + save_helper + r"""
} // namespace Vulkan
int main(int argc, char** argv) {
    assert(argc == 2);
    using namespace Vulkan;
    const std::filesystem::path dir{argv[1]};
    GraphicsPipelineCacheKey key{};
    key.unique_hashes[1] = 0x1234;
    Environments envs{};
    const auto cache = dir / "vulkan.bin";
    const auto output = dir / "ns1_failed_shader_0000000000001234.bin";
    assert(!SaveFailedNs1ShaderEnvironmentReplay(key, envs, cache, 0, 0, 19));
    assert(!SaveFailedNs1ShaderEnvironmentReplay(key, envs, cache, 0, 17, 19));
    assert(!std::filesystem::exists(output));
    envs.envs[1].serializable = false;
    assert(!SaveFailedNs1ShaderEnvironmentReplay(key, envs, cache, 0, 1, 19));
    assert(!std::filesystem::exists(output));
    envs.envs[1].serializable = true;
    assert(SaveFailedNs1ShaderEnvironmentReplay(key, envs, cache, 0, 16, 19));
    assert(std::filesystem::file_size(output) > 160);
    assert(!SaveFailedNs1ShaderEnvironmentReplay(key, envs, cache, 16, 17, 19));
    assert(!SaveFailedNs1ShaderEnvironmentReplay(key, envs, cache, 0, 1, 19));
    assert(std::filesystem::file_size(output) > 160);

    key.unique_hashes[1] = 0x2345;
    const auto output2 = dir / "ns1_failed_shader_0000000000002345.bin";
    oversize = true;
    assert(!SaveFailedNs1ShaderEnvironmentReplay(key, envs, cache, 0, 1, 19));
    assert(!std::filesystem::exists(output2));
    assert(!std::filesystem::exists(output2.string() + ".tmp"));
    oversize = false;
    interrupt = true;
    assert(!SaveFailedNs1ShaderEnvironmentReplay(key, envs, cache, 0, 1, 19));
    assert(!std::filesystem::exists(output2));
    assert(!std::filesystem::exists(output2.string() + ".tmp"));
    interrupt = false;
    assert(SaveFailedNs1ShaderEnvironmentReplay(key, envs, cache, 0, 1, 19));
    assert(!SaveFailedNs1ShaderEnvironmentReplay(
        key, envs, std::filesystem::path{}, 0, 1, 19));
    return 0;
}
"""
with tempfile.TemporaryDirectory(prefix="fc27-failed-replay-") as directory:
    path = Path(directory)
    source_path = path / "replay.cpp"
    source_path.write_text(replay_cpp)
    for cc in compilers:
        binary = path / ("replay-" + cc.replace("+", "p"))
        result = subprocess.run(
            [cc, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror",
             "-pedantic", "-fsanitize=undefined", "-fno-sanitize-recover=all",
             str(source_path), "-o", str(binary)],
            capture_output=True, text=True, timeout=50)
        assert result.returncode == 0, (cc, result.stderr[-3500:])
        replay_dir = path / ("replay-data-" + cc.replace("+", "p"))
        replay_dir.mkdir()
        run = subprocess.run([str(binary), str(replay_dir)],
                             capture_output=True, text=True, timeout=30)
        assert run.returncode == 0, (cc, run.stderr[-2500:])
print("FC27_FAILED_REPLAY_HOST_PASS source_extracted=1 bounded=16 "
      "missing_source=reject overwrite=reject oversized=reject interruption=cleanup "
      "gcc=1 clang=1 ubsan=1 PS5=NOT_TESTED")
