// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Linux graphical qualification only. No kernel layout change, no guest-memory
// mutation, no per-wait logging. Copy bounded owner names while the SVC owns
// the objects; the frontend emits only the existing stalled-thread snapshot.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string_view>

namespace Eden::GuestWaitWitness {
struct Name {
    std::array<char, 80> text{};
    void Assign(std::string_view value) {
        text.fill(0);
        const auto size = std::min(value.size(), text.size() - 1);
        std::copy_n(value.begin(), size, text.begin());
    }
};
struct Event { const void* object{}; Name name{}; };
struct Target { std::uint32_t handle{}; Name type{}; Name owner{}; };
struct Wait {
    std::uint64_t tid{};
    std::int64_t timeout_ns{};
    unsigned count{};
    std::array<Target, 8> targets{};
};
inline std::mutex mutex;
inline std::array<Event, 512> events{};
inline std::array<Wait, 32> waits{};
inline void RegisterEvent(const void* object, std::string_view name) {
    std::scoped_lock lock{mutex};
    Event* empty{};
    for (auto& event : events) {
        if (event.object == object) { event.name.Assign(name); return; }
        if (!event.object && !empty) empty = &event;
    }
    if (empty) { empty->object = object; empty->name.Assign(name); }
}
inline void UnregisterEvent(const void* object) {
    std::scoped_lock lock{mutex};
    for (auto& event : events) {
        if (event.object == object) { event = {}; return; }
    }
}
template<class Object, class Handle>
void Record(std::uint64_t tid, std::int64_t timeout_ns, unsigned count,
            Object* const* objects, const Handle* handles) {
    std::scoped_lock lock{mutex};
    Wait* entry{};
    for (auto& wait : waits) {
        if (wait.tid == tid) { entry = &wait; break; }
        if (!wait.tid && !entry) entry = &wait;
    }
    if (!entry) return;
    *entry = {};
    entry->tid = tid;
    entry->timeout_ns = timeout_ns;
    entry->count = count;
    for (unsigned i = 0; i < std::min<unsigned>(count, entry->targets.size()); ++i) {
        auto& target = entry->targets[i];
        target.handle = static_cast<std::uint32_t>(handles[i]);
        target.type.Assign(objects[i]->GetTypeName());
        for (const auto& event : events) {
            if (event.object == objects[i]) { target.owner = event.name; break; }
        }
    }
}
inline void Complete(std::uint64_t tid) {
    std::scoped_lock lock{mutex};
    for (auto& wait : waits) {
        if (wait.tid == tid) { wait = {}; return; }
    }
}
inline Wait Snapshot(std::uint64_t tid) {
    std::scoped_lock lock{mutex};
    for (const auto& wait : waits) if (wait.tid == tid) return wait;
    return {};
}
inline void Reset() {
    std::scoped_lock lock{mutex};
    events.fill({});
    waits.fill({});
}
} // namespace Eden::GuestWaitWitness
