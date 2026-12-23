#!/usr/bin/env python3
"""Exercise the selected GraphicBuffer C++ owner: duplicate/pin/rollback/release."""
from pathlib import Path
import os
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root / "encore-active/eden/src/core/hle/service/nvnflinger/ui/graphic_buffer.cpp").read_text()
hdr = (root / "encore-active/eden/src/core/hle/service/nvnflinger/ui/graphic_buffer.h").read_text()
producer = (root / "encore-active/eden/src/core/hle/service/nvnflinger/buffer_queue_producer.cpp").read_text()
nvmap = (root / "encore-active/eden/src/core/hle/service/nvdrv/core/nvmap.cpp").read_text()

assert "[[nodiscard]] bool HasValidNvMapBacking() const noexcept" in hdr
device = (root / "encore-active/eden/src/core/hle/service/nvdrv/devices/nvmap.cpp").read_text()
assert "bool device_locked{};" in (root / "encore-active/eden/src/core/hle/service/nvdrv/core/nvmap.h").read_text()
assert "bool was_device_locked;" in (root / "encore-active/eden/src/core/hle/service/nvdrv/core/nvmap.h").read_text()
assert "handle_description->device_locked = true;" in device
assert "handle_description->device_share_owner.SetObject(process);" in device
# Unlike ioctl-controlled retirement, the true owner is the final Handle
# shared_ptr, which is allowed to outlive guest free or CloseSession.
nvmap_header = (root / "encore-active/eden/src/core/hle/service/nvdrv/core/nvmap.h").read_text()
assert "Kernel::KScopedAutoObject<Kernel::KProcess> device_share_owner;" in nvmap_header
share_destructor = nvmap.split("NvMap::Handle::~Handle() {", 1)[1].split(
    "NvResult NvMap::Handle::Alloc(", 1)[0]
assert "device_share_owner.IsNotNull()" in share_destructor
assert "UnlockForDeviceAddressSpace(address, size)" in share_destructor
assert "UnlockForDeviceAddressSpace(" not in device.split("NvResult nvmap::IocFree(", 1)[1]
assert "UnlockHandleMemory(" not in nvmap
assert "UnlockHandleMemory(" not in src
assert "bool m_has_nvmap_pin{};" in hdr
assert "bool m_has_session_lease{};" in hdr
assert "std::size_t m_session_id{};" in hdr
assert "const auto session = m_nvmap->RetainHandleSession(this->BufferId());" in src
assert "if (!session) return;" in src
assert "m_nvmap->ReleaseHandleSession(m_session_id);" in src
assert "m_nvmap->UnlockHandleMemory(" not in src
assert src.index("RetainHandleSession(this->BufferId())") < src.index(
    "handle->Duplicate(true)") < src.index("PinHandle(this->BufferId(), false)")
assert src.index("m_nvmap->UnpinHandle(this->BufferId())") < src.rindex(
    "m_nvmap->FreeHandle(this->BufferId(), true)") < src.index(
    "m_nvmap->ReleaseHandleSession(m_session_id);")
container = (root / "encore-active/eden/src/core/hle/service/nvdrv/core/container.cpp").read_text()
lease_method = container.split("std::optional<SessionId> Container::RetainSessionForHandle(", 1)[1].split(
    "void Container::CloseSession(", 1)[0]
assert lease_method.index("impl->session_guard") < lease_method.index(
    "impl->file.GetHandle(handle_id)") < lease_method.index("handle->mutex")
assert "handle->native_retired" in lease_method
assert "handle->session_id.id >= impl->sessions.size()" in lease_method
assert "++session.ref_count;" in lease_method
assert "duplicated = handle->Duplicate(true) == Nvidia::NvResult::Success;" in src
assert "if (!m_nvmap->PinHandle(this->BufferId(), false))" in src
assert "m_has_nvmap_pin = true;" in src
assert "if (m_has_nvmap_pin) {" in src
assert src.count("(void)m_nvmap->FreeHandle(this->BufferId(), true);") == 2
assert "if (freed && freed->can_unlock)" not in src
assert "return NvResult::BadValue;" in nvmap.split("NvResult NvMap::Handle::Duplicate(", 1)[1].split(
    "NvMap::NvMap(", 1)[0]
prealloc = producer.split("Status BufferQueueProducer::SetPreallocatedBuffer(", 1)[1].split(
    "Kernel::KReadableEvent*", 1)[0]
assert prealloc.index("auto graphic_buffer = std::make_shared<GraphicBuffer>(nvmap, buffer);") < prealloc.index(
    "if (!graphic_buffer->HasValidNvMapBacking()) {") < prealloc.index("slots[slot] = {};")
assert "return Status::BadValue;" in prealloc
assert "if (buffer) {" in prealloc  # zero-ID/empty guest buffers remain accepted
# Native VI2 bypasses SetPreallocatedBuffer and must also reject the
# same missing/retired/unpinned NVMap backing before publishing a slot.
gsv = (root / "encore-active/eden/src/core/hle/service/am/service/graphics_supervisor.cpp").read_text()
vi2 = gsv.split("void Present(HLERequestContext& ctx) {", 1)[1].split(
    "void Cancel(HLERequestContext& ctx) {", 1)[0]
assert "auto& graphic=storage->emplace(nv.GetNvMapFile(),native);" in vi2
assert "if (!graphic.HasValidNvMapBacking()) {" in vi2
assert "result=Kernel::ResultInvalidState;" in vi2.split(
    "if (!graphic.HasValidNvMapBacking()) {", 1)[1].split("}", 1)[0]
assert vi2.index("if (!graphic.HasValidNvMapBacking()) {") < vi2.index(
    "c->producer->AttachBuffer(&idx,buffer,true);")
assert vi2.index("if (!graphic.HasValidNvMapBacking()) {") < vi2.index(
    "c->queued[slot]=idx;")
assert "slots[slot].buffer_state != BufferState::Free" in prealloc
assert "slots[slot].needs_cleanup_on_release" in prealloc
assert "core->is_abandoned" in prealloc and "core->is_allocating" in prealloc
assert prealloc.index("slots[slot].buffer_state != BufferState::Free") < prealloc.index(
    "auto graphic_buffer = std::make_shared<GraphicBuffer>(nvmap, buffer);")

# Compile the actual selected constructor/destructor methods, not a copied
# reproduction. Stub only the kernel/NvMap dependencies and inspect ownership.
owner_methods = "namespace Service::android {" + src.split("namespace Service::android {", 1)[1]
harness = r"""
#include <cassert>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
using u32 = std::uint32_t;
using u64 = std::uint64_t;
namespace Service::Nvidia {
enum class NvResult { Success, BadValue };
namespace NvCore {
struct NvMap {
    struct Handle {
        bool retired{};
        int internal_dupes{}, pins{};
        NvResult Duplicate(bool) {
            if (retired) return NvResult::BadValue;
            ++internal_dupes;
            return NvResult::Success;
        }
    };
    std::map<u32, std::shared_ptr<Handle>> handles;
    bool fail_pin{};
    int pin_attempts{}, unpin_count{}, free_count{};
    int session_ref_count{1}, session_retain_count{}, session_release_count{}, unlock_count{};
    std::optional<std::size_t> RetainHandleSession(u32 id) {
        const auto h = GetHandle(id);
        if (!h || h->retired || session_ref_count <= 0) return {};
        ++session_ref_count;
        ++session_retain_count;
        return std::size_t{7};
    }
    void ReleaseHandleSession(std::size_t id) {
        assert(id == 7 && session_ref_count > 1);
        --session_ref_count;
        ++session_release_count;
    }
     std::shared_ptr<Handle> GetHandle(u32 id) {
        const auto it = handles.find(id);
        return it == handles.end() ? nullptr : it->second;
    }
    u64 PinHandle(u32 id, bool) {
        ++pin_attempts;
        auto h = GetHandle(id);
        if (!h || h->retired || fail_pin) return 0;
        ++h->pins;
        return 0x100000 + id;
    }
    void UnpinHandle(u32 id) {
        auto h = GetHandle(id);
        assert(h && h->pins > 0);
        --h->pins;
        ++unpin_count;
    }
    struct FreeInfo { bool can_unlock{}; std::uint64_t address{}; };
    void UnlockHandleMemory(std::size_t id, const FreeInfo& info) {
        assert(id == 7 && info.can_unlock && info.address);
        ++unlock_count;
    }
    std::optional<FreeInfo> FreeHandle(u32 id, bool internal) {
        auto h = GetHandle(id);
        assert(internal && h && h->internal_dupes > 0);
        --h->internal_dupes;
        ++free_count;
        return FreeInfo{};
    }
};
}
}
namespace Service::android {
enum class PixelFormat { Empty };
struct NvGraphicBuffer {
    u32 buffer_id{};
    NvGraphicBuffer() = default;
    NvGraphicBuffer(u32, u32, PixelFormat, u32) {}
    u32 BufferId() const { return buffer_id; }
};
class GraphicBuffer final : public NvGraphicBuffer {
public:
    GraphicBuffer(u32, u32, PixelFormat, u32);
    GraphicBuffer(Nvidia::NvCore::NvMap&, std::shared_ptr<NvGraphicBuffer>);
    ~GraphicBuffer();
    bool HasValidNvMapBacking() const noexcept {
        return !m_nvmap || BufferId() == 0 || m_has_nvmap_pin;
    }
private:
    Nvidia::NvCore::NvMap* m_nvmap{};
    bool m_has_nvmap_pin{};
    std::size_t m_session_id{};
    bool m_has_session_lease{};
};
}
__OWNER_METHODS__
int main() {
    using namespace Service;
    using namespace Service::android;
    Nvidia::NvCore::NvMap nvmap;
    auto buffer = std::make_shared<NvGraphicBuffer>();
    buffer->buffer_id = 4;
    nvmap.handles[4] = std::make_shared<Nvidia::NvCore::NvMap::Handle>();
    {
        GraphicBuffer owner{nvmap, buffer};
        assert(owner.HasValidNvMapBacking());
        assert(nvmap.handles[4]->internal_dupes == 1 && nvmap.handles[4]->pins == 1);
    }
    assert(nvmap.unpin_count == 1 && nvmap.free_count == 1);
    assert(nvmap.session_retain_count == 1 && nvmap.session_release_count == 1);
    assert(nvmap.session_ref_count == 1);
    assert(nvmap.handles[4]->internal_dupes == 0 && nvmap.handles[4]->pins == 0);

    // Rejected duplicate must not also pin or release another owner's ref.
    nvmap.handles[4]->retired = true;
    {
        GraphicBuffer missing{nvmap, buffer};
        assert(!missing.HasValidNvMapBacking());
    }
    assert(nvmap.pin_attempts == 1 && nvmap.unpin_count == 1 && nvmap.free_count == 1);
    assert(nvmap.session_retain_count == 1 && nvmap.session_release_count == 1);
    nvmap.handles[4]->retired = false;

    // Partial acquisition rolls the successfully acquired duplicate back
    // exactly once, and must not corrupt another owner's pin.
    nvmap.fail_pin = true;
    nvmap.handles[4]->pins = 1;
    {
        GraphicBuffer failed{nvmap, buffer};
        assert(!failed.HasValidNvMapBacking());
        assert(nvmap.handles[4]->internal_dupes == 0);
        assert(nvmap.handles[4]->pins == 1);
    }
    assert(nvmap.unpin_count == 1 && nvmap.free_count == 2);
    assert(nvmap.session_retain_count == 2 && nvmap.session_release_count == 2);
    nvmap.fail_pin = false;

    // Missing handle and empty NvGraphicBuffer are different wire cases.
    buffer->buffer_id = 404;
    {
        GraphicBuffer missing{nvmap, buffer};
        assert(!missing.HasValidNvMapBacking());
    }
    assert(nvmap.unpin_count == 1 && nvmap.free_count == 2);
    assert(nvmap.session_retain_count == 2 && nvmap.session_release_count == 2);
    buffer->buffer_id = 0;
    {
        GraphicBuffer empty{nvmap, buffer};
        assert(empty.HasValidNvMapBacking());
    }
    assert(nvmap.unpin_count == 1 && nvmap.free_count == 2);
    assert(nvmap.session_ref_count == 1);
    assert(nvmap.session_retain_count == nvmap.session_release_count);
}
""".replace("__OWNER_METHODS__", owner_methods)
with tempfile.TemporaryDirectory(prefix="encore-graphic-nvmap-") as tmp:
    source = Path(tmp) / "owner.cpp"
    binary = Path(tmp) / "owner"
    source.write_text(harness)
    subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++20", "-Wall",
                    "-Wextra", "-Werror", "-O1", "-g",
                    "-fsanitize=address,undefined", str(source), "-o", str(binary)],
                   check=True, timeout=60)
    subprocess.run([str(binary)], check=True, timeout=20)
print("NS2_GRAPHIC_NVMAP_OWNERSHIP_HOST_PASS valid=1 retired=1 rollback=1 missing=1 zero_id=1")

# Compile the actual selected NvMap Handle constructor and destructor. These
# own exactly one device share, independent of FD, GraphicBuffer and retained
# GetHandle lookups. The test reproduces Lichii #3476's guest-first leak with
# the Encore production destructor and verifies process lifetime too.
handle_owner_methods = "NvMap::Handle::Handle(" + nvmap.split(
    "NvMap::Handle::Handle(", 1)[1].split("NvResult NvMap::Handle::Alloc(", 1)[0]
device_share_harness = r"""
#include <cassert>
#include <cstdint>
#include <memory>
using u32 = std::uint32_t;
using u64 = std::uint64_t;
#define LOG_ERROR(...) ((void)0)
namespace Kernel {
struct KernelCore {};
struct Result {
    int raw{};
    bool IsError() const { return false; }
};
struct PageTable {
    int* shares{};
    Result UnlockForDeviceAddressSpace(u64 address, u64 size) {
        assert(address == 0x2000 && size == 0x1000 && *shares > 0);
        --*shares;
        return {};
    }
};
struct KProcess {
    PageTable page_table;
    int refs{};
    void Open(KernelCore&) { ++refs; }
    void Close(KernelCore&) { assert(refs > 0); --refs; }
    PageTable& GetPageTable() { return page_table; }
};
template <typename T>
struct KScopedAutoObject {
    KernelCore& kernel;
    T* pointer{};
    explicit KScopedAutoObject(KernelCore& k) : kernel(k) {}
    ~KScopedAutoObject() { if (pointer) pointer->Close(kernel); }
    bool IsNotNull() const { return pointer != nullptr; }
    T* operator->() { return pointer; }
    void SetObject(T* p) {
        if (pointer) pointer->Close(kernel);
        pointer = p;
        if (pointer) pointer->Open(kernel);
    }
};
}
namespace Service::Nvidia::NvCore {
struct NvMap {
    struct Handle {
        using Id = u32;
        u64 size{}, aligned_size{}, orig_size{}, address{};
        Id id{};
        struct Flags { u32 raw{}; } flags;
        Kernel::KScopedAutoObject<Kernel::KProcess> device_share_owner;
        Handle(Kernel::KernelCore&, u64, Id);
        ~Handle();
    };
};
}
namespace Service::Nvidia::NvCore {
__EXACT_HANDLE_METHODS__
}
int main() {
    using Service::Nvidia::NvCore::NvMap;
    Kernel::KernelCore kernel;
    int shared{};
    Kernel::KProcess process{{&shared}};
    const auto acquire = [&](u32 id) {
        auto handle = std::make_shared<NvMap::Handle>(kernel, 0x1000, id);
        handle->address = 0x2000;
        ++shared;  // Exactly one successful IocAlloc page-table device share.
        handle->device_share_owner.SetObject(&process);
        return handle;
    };
    {
        auto guest = acquire(4);
        auto display = guest;
        guest.reset();  // Guest last ref goes first.
        assert(shared == 1 && process.refs == 1);
        display.reset();
        assert(shared == 0 && process.refs == 0);
    }
    {
        auto guest = acquire(8);
        auto display = guest;
        display.reset();  // Display goes first.
        assert(shared == 1);
        guest.reset();
        assert(shared == 0);
    }
    {
        auto guest = acquire(12);
        auto display = guest;
        auto held_lookup = guest; // Temporarily retained GetHandle shared_ptr.
        guest.reset();
        display.reset();
        assert(shared == 1 && process.refs == 1);
        held_lookup.reset(); // Last owner, not last ioctl, returns the share.
        assert(shared == 0 && process.refs == 0);
    }
    {
        auto first = acquire(16);
        auto overlapping = acquire(20); // Two separate real page-table shares.
        assert(shared == 2 && process.refs == 2);
        first.reset();
        assert(shared == 1 && process.refs == 1);
        overlapping.reset();
        assert(shared == 0 && process.refs == 0);
    }
    {
        auto unallocated = std::make_shared<NvMap::Handle>(kernel, 0x1000, 24);
        unallocated->address = 0x2000;
        // A failed IocAlloc never sets device_share_owner.
    }
    assert(shared == 0 && process.refs == 0);
}
""".replace("__EXACT_HANDLE_METHODS__", handle_owner_methods)
with tempfile.TemporaryDirectory(prefix="encore-nvmap-device-share-") as tmp:
    source = Path(tmp) / "device_share.cpp"
    binary = Path(tmp) / "device_share"
    source.write_text(device_share_harness)
    subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++20", "-Wall",
                    "-Wextra", "-Werror", "-O1", "-g",
                    "-fsanitize=address,undefined", str(source), "-o", str(binary)],
                   check=True, timeout=60)
    subprocess.run([str(binary)], check=True, timeout=20)
print("NS2_NVMAP_FINAL_DEVICE_SHARE_OWNER_HOST_PASS guest_first=1 display_first=1 held_lookup=1 overlapping=2 failed_alloc=0 process_ref=0")


# Compile the production SetPreallocatedBuffer method itself. Refuse an
# outstanding producer/compositor owner and leave its image, fence and
# notification state intact. A genuinely free slot may still be replaced.
prealloc_method = "Status BufferQueueProducer::SetPreallocatedBuffer(" + prealloc
prealloc_harness = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <memory>
#include <mutex>
using s32 = std::int32_t;
using u32 = std::uint32_t;
#define LOG_DEBUG(...) ((void)0)
namespace Service::Nvidia::NvCore { struct NvMap {}; }
namespace Service::android {
enum class Status : s32 { NoError=0, WouldBlock=-11, NoInit=-19, BadValue=-22 };
enum class BufferState : u32 { Free, Dequeued, Queued, Acquired };
enum class PixelFormat : u32 { Rgba, Bgra };
struct NvGraphicBuffer {
    u32 id{1}, width{128}, height{64};
    PixelFormat format{PixelFormat::Rgba};
    u32 Width() const { return width; }
    u32 Height() const { return height; }
    PixelFormat Format() const { return format; }
};
struct GraphicBuffer {
    u32 id{};
    bool good{};
    GraphicBuffer(Nvidia::NvCore::NvMap&, std::shared_ptr<NvGraphicBuffer> b)
        : id(b ? b->id : 0), good(!b || b->id != 99) {}
    bool HasValidNvMapBacking() const noexcept { return good; }
};
struct Fence {
    u32 value{};
    static Fence NoFence() { return {}; }
};
struct BufferSlot {
    std::shared_ptr<GraphicBuffer> graphic_buffer{};
    BufferState buffer_state{BufferState::Free};
    bool needs_cleanup_on_release{}, is_preallocated{};
    Fence fence{};
    std::uint64_t frame_number{};
};
struct BufferQueueDefs { static constexpr s32 NUM_BUFFER_SLOTS=4; };
struct BufferQueueCore {
    std::mutex mutex;
    std::array<BufferSlot, 4> slots{};
    bool is_abandoned{}, is_allocating{};
    s32 override_max_buffer_count{};
    u32 default_width{}, default_height{};
    PixelFormat default_buffer_format{PixelFormat::Rgba};
    int wakeups{};
    s32 GetPreallocatedBufferCountLocked() const {
        return static_cast<s32>(std::count_if(slots.begin(),slots.end(),
                   [](const auto& s) { return s.is_preallocated; }));
    }
    void SignalDequeueCondition() { ++wakeups; }
};
struct Event { int signals{}; void Signal(int) { ++signals; } };
struct Context { int kernel{}; };
class BufferQueueProducer {
public:
    BufferQueueProducer(std::shared_ptr<BufferQueueCore> c, Nvidia::NvCore::NvMap& n, Context& s, Event& e)
        : core(std::move(c)), slots(core->slots), nvmap(n), service_context(s), buffer_wait_event(&e) {}
    Status SetPreallocatedBuffer(s32 slot, const std::shared_ptr<NvGraphicBuffer>& buffer);
private:
    std::shared_ptr<BufferQueueCore> core;
    std::array<BufferSlot, 4>& slots;
    Nvidia::NvCore::NvMap& nvmap;
    Context& service_context;
    Event* buffer_wait_event;
};
__PREALLOC_METHOD__
} // namespace Service::android
int main() {
    using namespace Service::android;
    Service::Nvidia::NvCore::NvMap map;
    Context ctx;
    Event evt;
    auto core = std::make_shared<BufferQueueCore>();
    BufferQueueProducer producer(core,map,ctx,evt);
    auto a = std::make_shared<NvGraphicBuffer>();
    auto b = std::make_shared<NvGraphicBuffer>();
    b->id = 2;
    assert(producer.SetPreallocatedBuffer(1,a) == Status::NoError);
    auto old = core->slots[1].graphic_buffer;
    const int wakeups = core->wakeups;
    const int signals = evt.signals;
    // A replacement may not steal a queued, dequeued or acquired frame.
    for (auto state: {BufferState::Dequeued,BufferState::Queued,BufferState::Acquired}) {
        core->slots[1].buffer_state=state;
        core->slots[1].fence.value=17;
        assert(producer.SetPreallocatedBuffer(1,b) == Status::WouldBlock);
        assert(core->slots[1].graphic_buffer == old);
        assert(core->slots[1].fence.value == 17);
        assert(core->wakeups == wakeups && evt.signals == signals);
    }
    core->slots[1].buffer_state=BufferState::Free;
    core->slots[1].needs_cleanup_on_release=true;
    assert(producer.SetPreallocatedBuffer(1,b) == Status::WouldBlock);
    assert(core->slots[1].graphic_buffer == old);
    core->slots[1].needs_cleanup_on_release=false;
    core->is_allocating=true;
    assert(producer.SetPreallocatedBuffer(1,b) == Status::WouldBlock);
    core->is_allocating=false;
    core->is_abandoned=true;
    assert(producer.SetPreallocatedBuffer(1,b) == Status::NoInit);
    core->is_abandoned=false;
    // A failed NVMap pin must not touch the previous free slot.
    auto invalid=std::make_shared<NvGraphicBuffer>();
    invalid->id=99;
    assert(producer.SetPreallocatedBuffer(1,invalid) == Status::BadValue);
    assert(core->slots[1].graphic_buffer == old);
    // A valid free-slot replacement, and the historical empty-buffer
    // sentinel, must still be admitted without resource leaks.
    assert(producer.SetPreallocatedBuffer(1,b) == Status::NoError);
    assert(core->slots[1].graphic_buffer != old);
    assert(core->slots[1].graphic_buffer->id == 2);
    assert(producer.SetPreallocatedBuffer(2,{}) == Status::NoError);
    assert(core->slots[2].graphic_buffer->id == 0);
    assert(producer.SetPreallocatedBuffer(-1,b) == Status::BadValue);
}
""".replace("__PREALLOC_METHOD__", prealloc_method)
with tempfile.TemporaryDirectory(prefix="encore-nvnflinger-slot-") as tmp:
    source = Path(tmp) / "prealloc.cpp"
    binary = Path(tmp) / "prealloc"
    source.write_text(prealloc_harness)
    subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++20", "-Wall",
                    "-Wextra", "-Werror", "-O1", "-g",
                    "-fsanitize=address,undefined", str(source), "-o", str(binary)],
                   check=True, timeout=60)
    subprocess.run([str(binary)], check=True, timeout=20)
print("NS2_PREALLOC_ACTIVE_SLOT_HOST_PASS queued=1 dequeued=1 acquired=1 cleanup=1 rollback=1 free=1")


# Compile the actual selected NvMap final-reference retirement body, not
# a parallel model. A guest free must preserve the compositor's internal
# duplicate, pin, and live SMMU address. Last internal free must retire it.
retirement = ("namespace Service::Nvidia::NvCore {\n"
              "std::optional<NvMap::FreeInfo> NvMap::FreeHandleImpl(" + nvmap.split(
                  "std::optional<NvMap::FreeInfo> NvMap::FreeHandleImpl(", 1)[1].split(
                  "void NvMap::UnmapAllHandles(", 1)[0] + "\n}")
assert "handle_description->dupes == 0 &&" in retirement
assert "handle_description->internal_dupes == 0" in retirement
assert "handle_description->pins == 0)" in retirement
assert "handle_description.pins == 0 && handle_description.d_address == 0" in nvmap
# The last native pin must finalize orphaned guest handles, not allow the
# guest's last ioctl to destroy a still-mapped GMMU resource.
unpin_method = "void NvMap::UnpinHandle(" + nvmap.split(
    "void NvMap::UnpinHandle(", 1)[1].split(
    "void NvMap::DuplicateHandle(", 1)[0]
assert "handle_description->dupes == 0 &&" in unpin_method
assert "UnmapHandle(*handle_description)" in unpin_method
assert "TryRemoveHandle(*handle_description)" in unpin_method
retire_harness = r"""
#include <cassert>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <list>
#include <optional>
using u32 = std::uint32_t;
using u64 = std::uint64_t;
#define LOG_WARNING(...) ((void)0)
#define LOG_DEBUG(...) ((void)0)
namespace Service::Nvidia::NvCore {
struct NvMap {
    struct Handle {
        using Id = u32;
        u32 id{};
        std::mutex mutex;
        int dupes{1}, internal_dupes{}, pins{};
        bool native_retired{}, device_locked{};
        std::optional<std::list<std::shared_ptr<Handle>>::iterator> unmap_queue_entry{};
        u64 address{0x2000}, size{0x1000}, d_address{0x1000};
        struct Flags {
            struct Uncached { int Value() const { return 0; } } map_uncached;
        } flags;
    };
    struct FreeInfo {
        u64 address, size;
        bool was_uncached, was_device_locked, can_unlock;
    };
    std::map<u32, std::shared_ptr<Handle>> handles;
    std::list<std::shared_ptr<Handle>> unmap_queue;
    std::mutex unmap_queue_lock;
    int unmapped{};
    std::shared_ptr<Handle> GetHandle(u32 id) {
        const auto it = handles.find(id);
        return it == handles.end() ? nullptr : it->second;
    }
    void UnmapHandle(Handle& h) {
        assert(h.d_address && "double unmap");
        if (h.unmap_queue_entry) {
            unmap_queue.erase(*h.unmap_queue_entry);
            h.unmap_queue_entry.reset();
        }
        ++unmapped;
        h.d_address = 0;
    }
    bool TryRemoveHandle(const Handle& h) {
        if (h.dupes || h.internal_dupes || h.pins || h.d_address) return false;
        handles.erase(h.id);
        return true;
    }
    std::optional<FreeInfo> FreeHandleImpl(Handle::Id, bool, bool);
    void UnpinHandle(Handle::Id);
};
} // namespace Service::Nvidia::NvCore
__RETIRE_OWNER__
namespace Service::Nvidia::NvCore {
__UNPIN_OWNER__
}
int main() {
    using Service::Nvidia::NvCore::NvMap;
    NvMap nv;
    auto h = std::make_shared<NvMap::Handle>();
    h->id=4;
    h->dupes=1;
    h->internal_dupes=1;
    h->pins=1;
    h->device_locked=true;
    nv.handles[h->id]=h;
    const auto guest = nv.FreeHandleImpl(4, false, false);
    assert(guest && !guest->can_unlock && guest->was_device_locked);
    assert(h->dupes==0 && h->internal_dupes==1);
    assert(h->pins==1 && h->d_address==0x1000 && nv.unmapped==0);
    // The real GraphicBuffer destructor Unpins, then drops its duplicate.
    h->pins=0;
    const auto internal = nv.FreeHandleImpl(4, true, false);
    assert(internal && internal->was_device_locked);
    assert(h->dupes==0 && h->internal_dupes==0 && h->d_address==0);
    assert(nv.unmapped==1 && nv.handles.count(4)==0);

    // In reverse order, a released internal owner leaves guest pin state.
    auto other = std::make_shared<NvMap::Handle>();
    other->id=8;
    other->pins=1;
    other->internal_dupes=1;
    nv.handles[8]=other;
    assert(!nv.FreeHandleImpl(8, true, false)->was_device_locked);
    assert(other->dupes==1 && other->pins==1);
    assert(other->d_address==0x1000 && nv.unmapped==1);
    assert(nv.FreeHandleImpl(8, false, false));
    // Guest-last does not revoke a native GPU pin: the final unpin owns it.
    assert(other->d_address==0x1000 && other->pins==1 && nv.unmapped==1);
    nv.UnpinHandle(8);
    assert(other->d_address==0 && other->pins==0 && nv.unmapped==2);

    // Native exclusive finalization still rejects a displayed/pinned image
    // and only retires the truly last unpinned reference.
    auto native = std::make_shared<NvMap::Handle>();
    native->id=12;
    native->pins=1;
    nv.handles[12]=native;
    assert(!nv.FreeHandleImpl(12, false, true));
    assert(!native->native_retired && native->dupes==1);
    native->pins=0;
    assert(nv.FreeHandleImpl(12, false, true));
    assert(native->native_retired && native->dupes==0);
    assert(native->d_address==0 && nv.unmapped==3);
    assert(!nv.FreeHandleImpl(12, false, false));

    // Native AS-GPU can pin without any internal NVMap duplicate.
    // The guest frees its last handle while the GMMU mapping is live.
    auto native_pin = std::make_shared<NvMap::Handle>();
    native_pin->id=16;
    native_pin->pins=1;
    nv.handles[16]=native_pin;
    assert(nv.FreeHandleImpl(16, false, false));
    assert(native_pin->dupes==0 && native_pin->pins==1);
    assert(native_pin->d_address==0x1000 && nv.unmapped==3);
    assert(nv.GetHandle(16));
    nv.UnpinHandle(16);
    assert(native_pin->pins==0 && native_pin->d_address==0);
    assert(nv.unmapped==4 && !nv.GetHandle(16));

    // For ordinary VI2, unpinning before the last internal release does
    // not unmap; the producer's internal duplicate remains the owner.
    auto vi2 = std::make_shared<NvMap::Handle>();
    vi2->id=20;
    vi2->dupes=1;
    vi2->internal_dupes=1;
    vi2->pins=1;
    nv.handles[20]=vi2;
    assert(nv.FreeHandleImpl(20, false, false));
    nv.UnpinHandle(20);
    assert(vi2->d_address==0x1000 && nv.unmapped==4);
    assert(nv.FreeHandleImpl(20, true, false));
    assert(vi2->d_address==0 && nv.unmapped==5);
    assert(!nv.GetHandle(20));
}
""".replace("__RETIRE_OWNER__", retirement).replace(
    "__UNPIN_OWNER__", unpin_method)
with tempfile.TemporaryDirectory(prefix="encore-nvmap-retained-pin-") as tmp:
    source = Path(tmp) / "retire.cpp"
    binary = Path(tmp) / "retire"
    source.write_text(retire_harness)
    subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++20", "-Wall",
                    "-Wextra", "-Werror", "-O1", "-g",
                    "-fsanitize=address,undefined", str(source), "-o", str(binary)],
                   check=True, timeout=60)
    subprocess.run([str(binary)], check=True, timeout=20)
print("NS2_NVMAP_RETAINED_PIN_HOST_PASS guest_last=1 internal_last=1 reverse=1 exclusive=1 native_pin_after_guest_free=1 vi2_last_owner=1")
