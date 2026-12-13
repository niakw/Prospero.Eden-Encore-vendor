#!/usr/bin/env python3
"""PS5 VI2 producer-fence bounds: source ownership and actual u32 ABI host fixture.

Legacy filename is preserved for the existing CI reference. Fence::num_fences
is unsigned in the pinned Eden header, contrary to the previous test's premise.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
supervisor = (root / "encore-active/eden/src"
              "/core/hle/service/am/service/graphics_supervisor.cpp").read_text()
header = (root / "sources/eden/src/core/hle/service/nvnflinger/ui/fence.h").read_text()
assert "u32 num_fences{};" in header
assert "std::array<Service::Nvidia::NvFence, 4> fences{};" in header
assert "static_assert(sizeof(Fence) == 36" in header
assert "const std::size_t fence_count = fence.num_fences;" in supervisor
assert "if (fence_count > fence.fences.size()) break;" in supervisor
assert "for (std::size_t i=0;i<fence_count;++i)" in supervisor
assert "fence.num_fences < 0" not in supervisor
fence_block = supervisor.split("const std::size_t fence_count = fence.num_fences;", 1)[1].split(
    "c.queued[slot].reset();", 1)[0]
assert fence_block.index("if (fence_count > fence.fences.size()) break;") < (
    fence_block.index("const auto& point=fence.fences[i];"))
assert "if (!done) break;" in fence_block
assert "IsSyncpointRetired(point.id,point.value)" in fence_block
assert "HasSyncpointExpired(" not in fence_block
assert fence_block.index("if (!done) break;") < fence_block.index("IncrementNativeDisplayRelease(")
assert fence_block.index("IncrementNativeDisplayRelease(") < fence_block.index("c.releases.Retire(slot)")
protocol=(root/"encore-active/eden/src/core/hle/service/am/service/graphics_supervisor_protocol.h").read_text()
ledger="struct Vi2ReleaseLedger {"+protocol.split("struct Vi2ReleaseLedger {",1)[1].split("\n};",1)[0]+"\n};"

fixture = r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>
#include <algorithm>
#include <array>
#include <optional>
#include "core/hle/service/nvnflinger/ui/fence.h"
using u64=std::uint64_t;
__LEDGER__

using Service::android::Fence;
static_assert(sizeof(Fence) == 36);
static_assert(std::is_unsigned_v<decltype(Fence{}.num_fences)>);

// The shipping fence-count check, with the loop's break replaced by return.
// The real header's 4-element array is used, not a synthetic length.
static bool CanInspect(const Fence& fence, std::size_t* inspected) {
    const std::size_t fence_count = fence.num_fences;
    if (fence_count > fence.fences.size()) return false;
    for (std::size_t i=0;i<fence_count;++i) {
        (void)fence.fences[i];
        ++*inspected;
    }
    return true;
}

int main() {
    Vi2ReleaseLedger ledger;
    ledger.last_issued=0xffffffffULL;
    assert(ledger.CanIssue(12) && !ledger.CanIssue(15));
    assert(ledger.Issue(12)==0x100000000ULL && !ledger.CanIssue(12));
    assert(ledger.Issue(2)==0x100000001ULL);
    // Slot 2 may be detached first, but the timeline cannot publish it yet.
    assert(ledger.Oldest(0xffffffffULL)==12);
    ledger.Retire(12);
    assert(ledger.Oldest(0x100000000ULL)==2);
    ledger.Retire(2);
    assert(!ledger.Oldest(0x100000001ULL) && ledger.CanIssue(12));
    ledger.last_issued=std::numeric_limits<u64>::max()-1;
    assert(!ledger.CanIssue(0));
    for (std::uint32_t n : {0u, 1u, 2u, 3u, 4u, 5u, 100u,
                             std::numeric_limits<std::uint32_t>::max()}) {
        Fence f{};
        f.num_fences = n;
        std::size_t inspected = 0;
        bool good = CanInspect(f, &inspected);
        assert(good == (n <= 4));
        assert(inspected == (good ? n : 0));
    }
}
""".replace("__LEDGER__",ledger)

manager = (root / "encore-active/eden/src/core/hle/service/nvdrv/core/syncpoint_manager.cpp").read_text()
def extract(signature):
    assert manager.count(signature) == 1
    return signature + manager.split(signature, 1)[1].split("\n}\n", 1)[0] + "\n}\n"

retirement_fixture = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <mutex>
using u32 = std::uint32_t;
using s32 = std::int32_t;
#define ASSERT(x) assert(x)

struct CounterBank {
    std::array<u32, 4> host{};
    std::array<u32, 4> guest{};
    u32 GetHostSyncpointValue(u32 id) const { return host.at(id); }
};
struct Host1x {
    CounterBank bank;
    const CounterBank& GetSyncpointManager() const { return bank; }
};
struct SyncpointInfo {
    bool reserved{};
    bool interface_managed{};
    u32 counter_min{};
    u32 counter_max{};
};
struct SyncpointManager {
    mutable std::mutex reservation_lock;
    Host1x host1x;
    std::array<SyncpointInfo, 4> syncpoints{};
    bool HasSyncpointExpired(u32, u32) const;
    bool IsSyncpointRetired(u32, u32) const;
};
__OLD__
__LIVE__

int main() {
    SyncpointManager m;
    auto& p = m.syncpoints[1];
    p = {true, true, 0, 0};
    m.host1x.bank.guest[1] = 100;
    m.host1x.bank.host[1] = 99;
    assert(!m.IsSyncpointRetired(1, 100)); // producer alone is insufficient
    m.host1x.bank.host[1] = 100;
    assert(!m.HasSyncpointExpired(1, 100)); // reproduce stale cached minimum
    assert(m.IsSyncpointRetired(1, 100));
    assert(p.counter_min == 0); // no mutation of legacy cached query state
    p.interface_managed = false;
    p.counter_max = 120;
    assert(!m.IsSyncpointRetired(1, 101));
    assert(m.IsSyncpointRetired(1, 100));
    m.host1x.bank.host[1] = 0xfffffffeU;
    assert(!m.IsSyncpointRetired(1, 1));
    m.host1x.bank.host[1] = 1;
    assert(m.IsSyncpointRetired(1, 0xffffffffU));
    p.reserved = false;
    assert(!m.IsSyncpointRetired(1, 0));
    assert(!m.IsSyncpointRetired(0, 0));
    assert(!m.IsSyncpointRetired(4, 0));
    assert(!m.IsSyncpointRetired(0xffffffffU, 0));
}
""".replace("__OLD__", extract("bool SyncpointManager::HasSyncpointExpired(u32 id, u32 threshold) const {")).replace(
    "__LIVE__", extract("bool SyncpointManager::IsSyncpointRetired(u32 id, u32 threshold) const {"))

compilers = [c for c in (shutil.which("clang++"), shutil.which("g++")) if c]
assert compilers, "C++20 host compiler missing"
with tempfile.TemporaryDirectory(prefix="eden-vi2-fence-u32-") as directory:
    tmp = Path(directory)
    source_dir = tmp / "core/hle/service/nvnflinger/ui"
    source_dir.mkdir(parents=True)
    (source_dir / "fence.h").write_text(header)
    common = tmp / "common"
    common.mkdir()
    (common / "common_types.h").write_text(
        "#pragma once\n#include <cstdint>\nusing u32=std::uint32_t;\n")
    nvdrv = tmp / "core/hle/service/nvdrv"
    nvdrv.mkdir(parents=True)
    (nvdrv / "nvdata.h").write_text(
        "#pragma once\n#include <cstdint>\nnamespace Service::Nvidia {"
        "struct NvFence { std::int32_t id; std::uint32_t value; };}\n")
    cpp = tmp / "fence.cpp"
    cpp.write_text(fixture)
    for compiler in compilers:
        exe = tmp / (Path(compiler).name + "-vi2")
        subprocess.run([compiler, "-std=c++20", "-O2", "-Wall", "-Wextra",
                        "-Werror", "-Wtype-limits", "-fsanitize=undefined",
                        "-fno-sanitize-recover=all", "-I", str(tmp), str(cpp),
                        "-o", str(exe)], check=True, timeout=45)
        subprocess.run([str(exe)], check=True, timeout=20)
    cpp = tmp / "retirement.cpp"
    cpp.write_text(retirement_fixture)
    for compiler in compilers:
        for opt in ("-O0", "-O2"):
            exe = tmp / (Path(compiler).name + "-retirement" + opt)
            subprocess.run([compiler, "-std=c++20", opt, "-Wall", "-Wextra",
                            "-Werror", "-fsanitize=undefined",
                            "-fno-sanitize-recover=all", str(cpp), "-o", str(exe)],
                           check=True, timeout=45)
            subprocess.run([str(exe)], check=True, timeout=20)
            print("VI2_LIVE_GPU_RETIREMENT_PASS", Path(compiler).name, opt,
                  "stale_min_reproduced=1 producer_only_rejected=1 invalid_rejected=1 wrap=1",
                  flush=True)
print("VI2_UNSIGNED_FENCE_COUNT_BOUNDS_PASS actual_header_u32=1 max=4 "
      "invalid_high_rejected=1 skip_unsafe_release=1")


# Compile the actual maintained VI2 BufferQueueProducer::AttachBuffer method
# (not a rewritten model). Exercise allocation and lock contention while
# preserving the blocking default for independent Android/Binder callers.
producer_source = (
    root / "encore-active/eden/src/core/hle/service/nvnflinger/buffer_queue_producer.cpp"
).read_text()
producer_header = (
    root / "encore-active/eden/src/core/hle/service/nvnflinger/buffer_queue_producer.h"
).read_text()
assert "bool nonblocking = false" in producer_header
attach_start = "Status BufferQueueProducer::AttachBuffer("
attach_end = "Status BufferQueueProducer::QueueBuffer("
assert producer_source.count(attach_start) == producer_source.count(attach_end) == 1
attach = attach_start + producer_source.split(attach_start, 1)[1].split(attach_end, 1)[0]
for contract in (
    "std::unique_lock lock{core->mutex, std::defer_lock};",
    "if (nonblocking) {",
    "if (!lock.try_lock() || core->is_allocating) {",
    "return Status::WouldBlock;",
    "lock.lock();",
    "core->WaitWhileAllocatingLocked();",
    "slots[*out_slot].buffer_state = BufferState::Dequeued;",
):
    assert contract in attach, contract
assert attach.index("if (!lock.try_lock() || core->is_allocating)") < (
    attach.index("core->WaitWhileAllocatingLocked();"))
assert "AttachBuffer(&idx,buffer,true)" in supervisor
assert "}else if(attached==android::Status::WouldBlock){" in supervisor
assert "result=Kernel::ResultBusy;" in supervisor

attach_fixture = r"""
#include <array>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
using s32 = std::int32_t;
#define LOG_ERROR(...) ((void)0)
#define LOG_DEBUG(...) ((void)0)
enum class Status {NoError, BadValue, WouldBlock, NoInit};
enum class BufferState {Free, Dequeued};
struct GraphicBuffer {s32 id{};};
struct Fence {
    static Fence NoFence() {return {};}
};
struct BufferSlot {
    std::shared_ptr<GraphicBuffer> graphic_buffer;
    BufferState buffer_state{BufferState::Free};
    bool needs_cleanup_on_release{};
    bool request_buffer_called{};
    Fence fence{};
};
struct BufferQueueCore {
    static constexpr s32 INVALID_BUFFER_SLOT = -1;
    mutable std::mutex mutex;
    bool is_allocating{}, is_abandoned{};
    std::array<BufferSlot, 4> slots{};
    s32 GetMaxBufferCountLocked(bool) const {return 4;}
    void WaitWhileAllocatingLocked() const {
        assert(!is_allocating); // blocking default is used only when idle
    }
};
class BufferQueueProducer {
public:
    explicit BufferQueueProducer(std::shared_ptr<BufferQueueCore> core_)
        : core{std::move(core_)}, slots{core->slots} {}
    Status AttachBuffer(s32*, const std::shared_ptr<GraphicBuffer>&, bool = false);
    std::shared_ptr<BufferQueueCore> core;
    std::array<BufferSlot, 4>& slots;
};
__ACTUAL_ATTACH__

int main() {
    auto core = std::make_shared<BufferQueueCore>();
    BufferQueueProducer producer{core};
    auto frame = std::make_shared<GraphicBuffer>();
    frame->id = 77;
    s32 slot = -17;
    assert(producer.AttachBuffer(nullptr, frame, true) == Status::BadValue);
    assert(producer.AttachBuffer(&slot, {}, true) == Status::BadValue);
    assert(slot == -17);

    core->is_allocating = true;
    assert(producer.AttachBuffer(&slot, frame, true) == Status::WouldBlock);
    assert(slot == -17 && !core->slots[0].graphic_buffer);
    core->is_allocating = false;

    // The guest VI2 request holds its service mutex; the producer lock can
    // be held on another thread. This call must return without that lock.
    std::unique_lock held{core->mutex};
    std::promise<Status> result;
    auto done = result.get_future();
    std::thread worker([&] {result.set_value(producer.AttachBuffer(&slot, frame, true));});
    const auto observed = done.wait_for(std::chrono::milliseconds{400});
    held.unlock(); // also lets a failing predecessor exit without hanging CI
    worker.join();
    assert(observed == std::future_status::ready);
    assert(done.get() == Status::WouldBlock && slot == -17);
    assert(!core->slots[0].graphic_buffer);

    // Cleanup-pending producer slots cannot be silently stolen.
    core->slots[0].needs_cleanup_on_release = true;
    assert(producer.AttachBuffer(&slot, frame, true) == Status::NoError);
    assert(slot == 1 && core->slots[1].graphic_buffer == frame);
    assert(core->slots[1].buffer_state == BufferState::Dequeued);
    assert(core->slots[1].request_buffer_called);
    core->slots[1].graphic_buffer.reset();
    core->slots[1].buffer_state = BufferState::Free;

    core->is_abandoned = true;
    slot = -29;
    assert(producer.AttachBuffer(&slot, frame, true) == Status::NoInit);
    assert(slot == -29);
    core->is_abandoned = false;

    for (auto& entry : core->slots) {
        entry.graphic_buffer = frame;
    }
    assert(producer.AttachBuffer(&slot, frame, true) == Status::WouldBlock);
    assert(slot == -29);

    for (auto& entry : core->slots) {
        entry.graphic_buffer.reset();
        entry.needs_cleanup_on_release = false;
    }
    // A regular Android caller still uses the original blocking default.
    assert(producer.AttachBuffer(&slot, frame) == Status::NoError);
    assert(slot == 0 && core->slots[0].graphic_buffer == frame);
}
""".replace("__ACTUAL_ATTACH__", attach)
with tempfile.TemporaryDirectory(prefix="eden-vi2-attach-") as directory:
    tmp = Path(directory)
    source_file = tmp / "attach.cpp"
    source_file.write_text(attach_fixture)
    for compiler in compilers:
        for opt in ("-O0", "-O2"):
            output = tmp / (Path(compiler).name + "-attach-" + opt[2:])
            subprocess.run(
                [compiler, "-std=c++20", opt, "-Wall", "-Wextra", "-Werror",
                 "-pthread", "-fsanitize=undefined", "-fno-sanitize-recover=all",
                 str(source_file), "-o", str(output)],
                check=True, timeout=45,
            )
            subprocess.run([str(output)], check=True, timeout=10)
            print("VI2_PRODUCER_NONBLOCKING_ATTACH_PASS", Path(compiler).name,
                  opt, "allocation_busy=1 contested_mutex=1 preserved_slot=1",
                  "cleanup=1 abandoned=1 binder_default=1", flush=True)
