#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compile the exact native cache reader and writer with a mock Vulkan device boundary."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "encore-active/eden/src/video_core/renderer_vulkan/vk_pipeline_cache_cost.cpp").read_text()
helper = source.split("// ENCORE_DRIVER_CACHE_HEADER_BEGIN", 1)[1].split(
    "// ENCORE_DRIVER_CACHE_HEADER_END", 1)[0]
begin = "vk::PipelineCache PipelineCache::LoadVulkanPipelineCache("
reader = begin + source.split(begin, 1)[1].split("\n} // namespace Vulkan", 1)[0]
assert reader.index("cache_size > kNativeDriverCacheStagingLimit") < reader.index("cache_data.resize(cache_size)")
assert reader.index("NativeDriverCacheHeaderMatches(driver_header") < reader.index("cache_data.resize(cache_size)")
assert reader.index("file.seekg(static_cast<std::streamoff>(header_size)") < reader.index("file.read(cache_data.data(), cache_size)")
save_begin = "void PipelineCache::SerializeVulkanPipelineCache("
save = save_begin + source.split(save_begin, 1)[1].split(begin, 1)[0]
native_save = save.split("#ifdef PS5_NATIVE", 1)[1].split("#else", 1)[0]
assert native_save.index("cache_size > kNativeDriverCacheStagingLimit") < native_save.index("cache_data.resize(cache_size)")
assert native_save.index("pipeline_cache.Read(&cache_size, cache_data.data())") < native_save.index("file.open(staging")
assert native_save.index("NativeDriverCacheHeaderMatches(driver_header") < native_save.index("file.open(staging")
assert native_save.index("file.close();") < native_save.index("std::filesystem::rename(staging, filename, rename_error);")
assert native_save.index("std::filesystem::rename(staging, filename, rename_error);") < native_save.index("last_cache_size.store(")
cpp = r"""
#include <algorithm>
#include <atomic>
#include <array>
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <new>
#include <mutex>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
using u32 = std::uint32_t;
using std::size_t;
#define PS5_NATIVE 1
#define EDEN_NS2_PIPELINE_CACHE_GUARD 1
bool throw_log{};
#define LOG_WARNING(...) do { if (throw_log) throw std::bad_alloc{}; } while(false)
#define LOG_ERROR(...) ((void)0)
#define LOG_INFO(...) do { if (throw_log) throw std::bad_alloc{}; } while(false)
constexpr u32 VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO = 17;
constexpr u32 VK_PIPELINE_CACHE_HEADER_VERSION_ONE = 1;
struct VkPipelineCacheHeaderVersionOne { unsigned char bytes[32]; };
struct VkPhysicalDeviceProperties {
    u32 vendorID = 0x1002, deviceID = 0x1234;
    unsigned char pipelineCacheUUID[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
};
struct VkPipelineCacheCreateInfo {
    u32 sType; const void* pNext; u32 flags; size_t initialDataSize; const void* pInitialData;
};
namespace Common::FS {
bool RemoveFile(const std::filesystem::path& p) { return std::filesystem::remove(p); }
}
constexpr int VK_SUCCESS = 0;
constexpr int VK_INCOMPLETE = 5;
namespace Eden::Performance { inline int VulkanTimer(int) { return 0; } }
namespace vk {
struct PipelineCache {
    size_t size;
    int query_result = VK_SUCCESS, read_result = VK_SUCCESS;
    size_t reported_size = 33, returned_size = 33;
    bool valid = true;
    std::array<unsigned char,32> header{};
    explicit operator bool() const { return valid; }
    int Read(size_t* bytes, void* data) const {
        if (!data) {
            *bytes = reported_size;
            return query_result;
        }
        const auto written = std::min(*bytes, returned_size);
        std::fill_n(static_cast<char*>(data), written, char(0xCD));
        std::copy_n(header.begin(), std::min(written,header.size()), static_cast<unsigned char*>(data));
        *bytes = returned_size;
        return read_result;
    }
};
}
struct Device {
    VkPhysicalDeviceProperties properties{};
    unsigned calls = 0;
    bool reject_nonempty = false;
    const Device& GetPhysical() const { return *this; }
    const VkPhysicalDeviceProperties& GetProperties() const { return properties; }
    Device& GetLogical() { return *this; }
    vk::PipelineCache CreatePipelineCache(VkPipelineCacheCreateInfo info) {
        ++calls;
        assert((info.initialDataSize == 0) == (info.pInitialData == nullptr));
        if (info.initialDataSize && reject_nonempty) throw std::runtime_error("mock driver reject");
        if (info.initialDataSize) {
            const auto* data = static_cast<const unsigned char*>(info.pInitialData);
            assert(data[0] == 32 && data[4] == 1 && data[8] == 2 && data[9] == 16);
            assert(data[32] == 0xAB);
        }
        return {info.initialDataSize};
    }
};
constexpr std::array<char,8> VULKAN_CACHE_MAGIC_NUMBER{'y','u','z','u','v','k','c','h'};
struct PipelineCache {
    Device device;
    vk::PipelineCache LoadVulkanPipelineCache(const std::filesystem::path&, u32);
    std::atomic_bool flush_worker_failed{false};
    std::atomic_size_t last_cache_size{17};
    void SerializeVulkanPipelineCache(const std::filesystem::path&,
                                             const vk::PipelineCache&, u32);
};
""" + helper + save + reader + r"""
using Header = std::array<unsigned char,32>;
void write_blob(const std::filesystem::path& file, Header header, bool body=true) {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    const u32 version=19;
    out.write(VULKAN_CACHE_MAGIC_NUMBER.data(),8);
    out.write(reinterpret_cast<const char*>(&version),4);
    if (body) {
        out.write(reinterpret_cast<const char*>(header.data()),header.size());
        out.put(static_cast<char>(0xAB));
    }
}
int main() {
    const std::filesystem::path file="driver.bin";
    PipelineCache cache;
    Header valid{};
    valid[0]=32; valid[4]=1; valid[8]=2; valid[9]=16;
    valid[12]=0x34; valid[13]=0x12;
    std::copy(std::begin(cache.device.properties.pipelineCacheUUID),
              std::end(cache.device.properties.pipelineCacheUUID), valid.begin()+16);
    assert(cache.LoadVulkanPipelineCache(file,19).size==0);
    write_blob(file,valid,false);
    assert(cache.LoadVulkanPipelineCache(file,19).size==0);
    for (const size_t index : {0u,4u,8u,12u,31u}) {
        Header wrong=valid; wrong[index]^=1;
        write_blob(file,wrong);
        unsigned before=cache.device.calls;
        assert(cache.LoadVulkanPipelineCache(file,19).size==0);
        assert(cache.device.calls==before+1);
        assert(std::filesystem::exists(file));
    }
    write_blob(file,valid);
    assert(cache.LoadVulkanPipelineCache(file,19).size==33);
    cache.device.reject_nonempty=true;
    unsigned before=cache.device.calls;
    assert(cache.LoadVulkanPipelineCache(file,19).size==0);
    assert(cache.device.calls==before+2);
    cache.device.reject_nonempty=false;
    std::filesystem::resize_file(file,12+ kNativeDriverCacheStagingLimit+1);
    before=cache.device.calls;
    assert(cache.LoadVulkanPipelineCache(file,19).size==0);
    assert(cache.device.calls==before+1 && std::filesystem::exists(file));
    write_blob(file, valid);
    const auto read_bytes = [](const std::filesystem::path& p) {
        std::ifstream in(p, std::ios::binary);
        return std::vector<char>(std::istreambuf_iterator<char>(in), {});
    };
    const auto old = read_bytes(file);
    const auto reject_save = [&](vk::PipelineCache driver) {
        cache.flush_worker_failed.store(false);
        cache.SerializeVulkanPipelineCache(file, driver, 19);
        assert(cache.flush_worker_failed.load() && cache.last_cache_size.load() == 17);
        assert(read_bytes(file) == old);
        assert(!std::filesystem::exists("driver.bin.new"));
    };
    vk::PipelineCache driver{0};
    driver.header=valid;
    driver.valid = false; reject_save(driver); driver.valid = true;
    driver.query_result = -1; reject_save(driver); driver.query_result = VK_SUCCESS;
    driver.reported_size = 0; reject_save(driver);
    driver.reported_size = kNativeDriverCacheStagingLimit + 1; reject_save(driver);
    driver.reported_size = 33;
    driver.read_result = VK_INCOMPLETE; reject_save(driver);
    driver.read_result = -1; reject_save(driver); driver.read_result = VK_SUCCESS;
    driver.returned_size = 31; reject_save(driver);
    driver.returned_size = 34; reject_save(driver);
    driver.returned_size = 33;
    for (const size_t index : {0u,4u,8u,12u,31u}) {
        driver.header=valid;
        driver.header[index]^=1;
        reject_save(driver);
    }
    driver.header=valid;
    // A rejected read must not even touch an existing staging pathname.
    std::ofstream("driver.bin.new").put('Q');
    driver.query_result=-1;
    throw_log=true;
    cache.flush_worker_failed.store(false);
    cache.SerializeVulkanPipelineCache(file,driver,19);
    assert(cache.flush_worker_failed && read_bytes(file)==old);
    assert(read_bytes("driver.bin.new")==std::vector<char>{'Q'});
    throw_log=false;
    std::filesystem::remove("driver.bin.new");
    driver.query_result=VK_SUCCESS;
    driver.returned_size = 32;
    // Force staging open and rename failures without damaging the old file.
    std::filesystem::create_directory("driver.bin.new");
    std::ofstream("driver.bin.new/blocker").put('x');
    cache.flush_worker_failed.store(false);
    cache.SerializeVulkanPipelineCache(file, driver, 19);
    assert(cache.flush_worker_failed.load() && cache.last_cache_size.load() == 17);
    assert(read_bytes(file) == old);
    std::filesystem::remove_all("driver.bin.new");
    std::filesystem::create_directory("blocked.bin");
    std::ofstream("blocked.bin/blocker").put('x');
    cache.flush_worker_failed.store(false);
    cache.SerializeVulkanPipelineCache("blocked.bin", driver, 19);
    assert(cache.flush_worker_failed.load() && cache.last_cache_size.load() == 17);
    assert(std::filesystem::exists("blocked.bin/blocker"));
    assert(!std::filesystem::exists("blocked.bin.new"));
    std::filesystem::remove_all("blocked.bin");
    cache.flush_worker_failed.store(false);
    throw_log=true;
    cache.SerializeVulkanPipelineCache(file, driver, 19);
    throw_log=false;
    assert(!cache.flush_worker_failed.load() && cache.last_cache_size.load() == 32);
    const auto saved = read_bytes(file);
    assert(saved.size() == 12 + 32);
    assert(std::equal(old.begin(), old.begin() + 12, saved.begin()));
    assert(std::equal(valid.begin(), valid.end(), saved.begin()+12,
                      [](unsigned char a,char b){return a==static_cast<unsigned char>(b);}));
    assert(!std::filesystem::exists("driver.bin.new"));
    auto other=driver;
    other.reported_size=other.returned_size=34;
    std::thread first([&] { cache.SerializeVulkanPipelineCache(file,driver,19); });
    std::thread second([&] { cache.SerializeVulkanPipelineCache(file,other,19); });
    first.join();
    second.join();
    const auto concurrent=read_bytes(file);
    assert(concurrent.size()==44 || concurrent.size()==46);
    assert(cache.last_cache_size.load()==concurrent.size()-12 && !cache.flush_worker_failed);
    assert(std::equal(valid.begin(),valid.end(),concurrent.begin()+12,
                      [](unsigned char a,char b){return a==static_cast<unsigned char>(b);}));
    assert(!std::filesystem::exists("driver.bin.new"));
    std::filesystem::remove(file);
}
"""
# Compile the other actual runtime owner with the same mocked driver and
# real filesystem. Its save method has no native-only header policy/receipt.
portable_source = (ROOT / "encore-active/eden/src/video_core/renderer_vulkan/vk_pipeline_cache.cpp").read_text()
portable_save = save_begin + portable_source.split(save_begin, 1)[1].split(begin, 1)[0]
assert portable_save.index("pipeline_cache.Read(&cache_size, cache_data.data())") < portable_save.index("file.open(staging")
assert portable_save.index("file.close();") < portable_save.index("std::filesystem::rename(staging, filename, rename_error);")
assert portable_save.index("std::filesystem::rename(staging, filename, rename_error);") < portable_save.index("last_cache_size.store(")
portable_cpp = cpp.split("// A driver blob is optional acceleration", 1)[0] + portable_save + r"""
int main() {
    const std::filesystem::path file="portable.bin", staging="portable.bin.new";
    PipelineCache cache;
    vk::PipelineCache driver{0};
    driver.header[0]=32; driver.header[4]=1;
    const auto read_bytes=[](const std::filesystem::path& p) {
        std::ifstream in(p,std::ios::binary);
        return std::vector<char>(std::istreambuf_iterator<char>(in), {});
    };
    cache.SerializeVulkanPipelineCache(file,driver,19);
    const auto old=read_bytes(file);
    assert(old.size()==45 && cache.last_cache_size==33 && !std::filesystem::exists(staging));
    const auto reject=[&](vk::PipelineCache d) {
        cache.SerializeVulkanPipelineCache(file,d,19);
        assert(read_bytes(file)==old && cache.last_cache_size==33);
        assert(!std::filesystem::exists(staging));
    };
    auto bad=driver; bad.valid=false; reject(bad);
    bad=driver; bad.query_result=-1; reject(bad);
    bad=driver; bad.reported_size=31; reject(bad);
    bad=driver; bad.read_result=VK_INCOMPLETE; reject(bad);
    bad=driver; bad.read_result=-1; reject(bad);
    bad=driver; bad.returned_size=31; reject(bad);
    bad=driver; bad.returned_size=34; reject(bad);
    std::filesystem::create_directory(staging);
    std::ofstream(staging / "blocker").put('Q');
    throw_log=true;
    cache.SerializeVulkanPipelineCache(file,driver,19);
    throw_log=false;
    assert(read_bytes(file)==old && cache.last_cache_size==33);
    assert(std::filesystem::exists(staging / "blocker"));
    std::filesystem::remove_all(staging);
    driver.returned_size=32;
    cache.SerializeVulkanPipelineCache(file,driver,19);
    assert(read_bytes(file).size()==44 && cache.last_cache_size==32);
    auto other=driver; other.reported_size=other.returned_size=34;
    std::thread first([&] { cache.SerializeVulkanPipelineCache(file,driver,19); });
    std::thread second([&] { cache.SerializeVulkanPipelineCache(file,other,19); });
    first.join();
    second.join();
    const auto concurrent=read_bytes(file);
    assert(concurrent.size()==44 || concurrent.size()==46);
    assert(cache.last_cache_size==concurrent.size()-12);
    assert(!std::filesystem::exists(staging));
    std::filesystem::remove(file);
}
"""

with tempfile.TemporaryDirectory(prefix="driver-cache-native-") as tmp:
    work = Path(tmp)
    file = work / "cache.cpp"
    file.write_text(cpp)
    for opt in ("-O0", "-O2"):
        exe = work / "cache"
        subprocess.run(["c++", "-std=c++20", opt, "-pthread", "-fsanitize=undefined",
                        "-fno-sanitize-recover=all", str(file), "-o", str(exe)],
                       check=True, cwd=work, timeout=60)
        subprocess.run([str(exe)], check=True, cwd=work, timeout=30)
    file.write_text(portable_cpp)
    for opt in ("-O0", "-O2"):
        exe=work/"portable"
        subprocess.run(["c++","-std=c++20",opt,"-pthread","-fsanitize=undefined",
                        "-fno-sanitize-recover=all",str(file),"-o",str(exe)],
                       check=True,cwd=work,timeout=60)
        subprocess.run([str(exe)],check=True,cwd=work,timeout=30)
print("PORTABLE_DRIVER_CACHE_SAVE_HOST_PASS rejected=8 complete=2 concurrent=1 O0=1 O2=1 mock_driver=1")
print("NATIVE_DRIVER_CACHE_HEADER_HOST_PASS valid=1 mismatch=5 oversized_sparse=1 driver_reject=1 rejected_saves=16 complete_save=1 receipt=1 read_before_open=1 concurrent=1 O0=1 O2=1 mock_driver=1")
