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
assert "bool m_has_nvmap_pin{};" in hdr
assert "duplicated = handle->Duplicate(true) == Nvidia::NvResult::Success;" in src
assert "if (!m_nvmap->PinHandle(this->BufferId(), false))" in src
assert "m_has_nvmap_pin = true;" in src
assert "if (m_has_nvmap_pin) {" in src
assert "(void)m_nvmap->FreeHandle(this->BufferId(), true);" in src
assert "return NvResult::BadValue;" in nvmap.split("NvResult NvMap::Handle::Duplicate(", 1)[1].split(
    "NvMap::NvMap(", 1)[0]
prealloc = producer.split("Status BufferQueueProducer::SetPreallocatedBuffer(", 1)[1].split(
    "Kernel::KReadableEvent*", 1)[0]
assert prealloc.index("auto graphic_buffer = std::make_shared<GraphicBuffer>(nvmap, buffer);") < prealloc.index(
    "if (!graphic_buffer->HasValidNvMapBacking()) {") < prealloc.index("slots[slot] = {};")
assert "return Status::BadValue;" in prealloc
assert "if (buffer) {" in prealloc  # zero-ID/empty guest buffers remain accepted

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
    std::optional<int> FreeHandle(u32 id, bool internal) {
        auto h = GetHandle(id);
        assert(internal && h && h->internal_dupes > 0);
        --h->internal_dupes;
        ++free_count;
        return 1;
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
    assert(nvmap.handles[4]->internal_dupes == 0 && nvmap.handles[4]->pins == 0);

    // Rejected duplicate must not also pin or release another owner's ref.
    nvmap.handles[4]->retired = true;
    {
        GraphicBuffer missing{nvmap, buffer};
        assert(!missing.HasValidNvMapBacking());
    }
    assert(nvmap.pin_attempts == 1 && nvmap.unpin_count == 1 && nvmap.free_count == 1);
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
    nvmap.fail_pin = false;

    // Missing handle and empty NvGraphicBuffer are different wire cases.
    buffer->buffer_id = 404;
    {
        GraphicBuffer missing{nvmap, buffer};
        assert(!missing.HasValidNvMapBacking());
    }
    assert(nvmap.unpin_count == 1 && nvmap.free_count == 2);
    buffer->buffer_id = 0;
    {
        GraphicBuffer empty{nvmap, buffer};
        assert(empty.HasValidNvMapBacking());
    }
    assert(nvmap.unpin_count == 1 && nvmap.free_count == 2);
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
