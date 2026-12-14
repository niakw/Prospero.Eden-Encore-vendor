#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Source proof for reviewed late upstream PS5/Lichii fixes.

0075: alpha-test references only participate when the comparison consumes them.
0081: worker-stop publication uses the same mutex as WaitForRequests' predicate.
Guest-bound guards: ClearEventWait registration, NVDisp fence count, H264 surface index.

No console/runtime claim is made by this source check.
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
owners = (ROOT / "encore-active/eden/native-hle-overrides.cmake").read_text()
fixed = (ROOT / "encore-active/eden/src/video_core/renderer_vulkan/fixed_pipeline_state.cpp").read_text()
pinned = (ROOT / "sources/eden/src/common/thread_worker.h").read_text()
active = (ROOT / "encore-active/eden/src/common/thread_worker.h").read_text()
nvctrl = (ROOT / "encore-active/eden/src/core/hle/service/nvdrv/devices/nvhost_ctrl.cpp").read_text()
nvdisp = (ROOT / "encore-active/eden/src/core/hle/service/nvdrv/devices/nvdisp_disp0.cpp").read_text()
h264 = (ROOT / "encore-active/eden/src/video_core/host1x/codecs/h264.cpp").read_text()
query_stream = (ROOT / "encore-active/eden/src/video_core/query_cache/query_stream.h").read_text()
bank_base = (ROOT / "encore-active/eden/src/video_core/query_cache/bank_base.h").read_text()
stable_slots = (ROOT / "encore-active/eden/src/video_core/query_cache/stable_slots.h").read_text()
vulkan_queries = (ROOT / "encore-active/eden/src/video_core/renderer_vulkan/vulkan_query_cache.cpp").read_text()

assert "#include <cmath>" in fixed
assert "const u32 packed_alpha_test = alpha_test_func.Value();" in fixed
assert "PackComparisonOp(Maxwell::ComparisonOp::Never_GL)" in fixed
assert "PackComparisonOp(Maxwell::ComparisonOp::Always_GL)" in fixed
assert "std::round(regs.alpha_test_ref * 255.0f) / 255.0f" in fixed

old = """            ++workers_stopped;
            wait_condition.notify_all();"""
new = """            {
                // Lichii #290 / PS5 patch 0081: WaitForRequests checks this predicate while
                // holding queue_mutex. Publish worker termination under the same mutex so a
                // notify cannot land between the predicate check and the condition wait.
                std::scoped_lock lock{queue_mutex};
                ++workers_stopped;
            }
            wait_condition.notify_all();"""
assert pinned.count(old) == 1
assert active.count(new) == 1
assert active.replace(new, old, 1) == pinned
wait = active.split("void WaitForRequests(", 1)[1].split("\n    }", 1)[0]
assert "std::unique_lock lock{queue_mutex};" in wait
assert "workers_stopped >= workers_queued" in wait

clear_wait = nvctrl.split("NvResult nvhost_ctrl::IocCtrlClearEventWait", 1)[1].split(
    "\nKernel::KEvent* nvhost_ctrl::QueryEvent", 1)[0]
assert "if (!event.registered)" in clear_wait
assert clear_wait.index("if (!event.registered)") < clear_wait.index("event.kevent->Clear")
assert "const EventState previous" in clear_wait
assert "if (event.wait_handle != 0)" in clear_wait
assert "DeregisterHostAction(event.assigned_syncpt, event.wait_handle)" in clear_wait
assert clear_wait.index("DeregisterHostAction(event.assigned_syncpt, event.wait_handle)") < clear_wait.index("event.kevent->Clear")
assert "if (previous == EventState::Waiting)" in clear_wait

destructor = nvctrl.split("nvhost_ctrl::~nvhost_ctrl() {", 1)[1].split(
    "\n}\n\nNvResult nvhost_ctrl::Ioctl1", 1)[0]
assert "if (event.wait_handle != 0)" in destructor
assert "DeregisterHostAction(event.assigned_syncpt, event.wait_handle)" in destructor
assert destructor.index("DeregisterHostAction(event.assigned_syncpt, event.wait_handle)") < destructor.index(
    "events_interface.FreeEvent(event.kevent)")
assert '"hle/service/nvdrv/devices/nvhost_ctrl.cpp"' in owners
assert '"core/hle/service/nvdrv/devices/nvhost_ctrl.cpp"' in owners
assert '"host1x/codecs/h264.cpp"' in owners
assert '"video_core/host1x/codecs/h264.cpp"' in owners
assert "encore_replace_video_source" in owners

# Guest-supplied fence counts must be bounded BEFORE indexing. Unlike the
# older clamp, rejecting the entire malformed layer also prevents a valid
# prefix from being presented without waiting for omitted producer fences.
composite = nvdisp.split("void nvdisp_disp0::Composite(", 1)[1].split(
    "\n}\n", 1)[0]
assert "const size_t num_fences = static_cast<size_t>(acquire.num_fences);" in composite
assert composite.index("if (num_fences > acquire.fences.size())") < composite.index(
    "for (size_t i = 0; i < num_fences; ++i)")
assert "Tegra::Host1x::SyncpointManager::NUM_MAX_SYNCPOINTS" in composite
assert "if (fence.id < 0)" in composite  # NoFence still accepted
assert composite.index("if (invalid_fence)") < composite.index(
    "output_layers.emplace_back(")
assert "output_fences.resize(first_fence);" in composite
# No valid image -> no empty renderer submission (which otherwise scans out
# black), and no false frame metrics for a rejected guest present.
assert composite.index("if (output_layers.empty())") < composite.index(
    "system.GPU().RequestComposite(")
assert composite.index("if (invalid_fence)") < composite.index(
    "if (output_layers.empty())")
# A valid fence does not authorize an unallocated or unmapped framebuffer.
# Prevent zero-address scanout and remove any staged fence from that layer.
assert "const auto handle = nvmap.GetHandle(layer.buffer_handle);" in composite
assert "std::scoped_lock lock{handle->mutex};" in composite
assert "handle->allocated && !handle->native_retired" in composite
assert "handle->pins > 0" in composite
assert "layer.offset < handle->size" in composite
assert "handle->d_address <= std::numeric_limits<u64>::max() - layer.offset" in composite
assert composite.index("if (!buffer_address)") < composite.index(
    "output_layers.emplace_back(")
assert composite.index("if (!buffer_address)") < composite.index(
    "if (output_layers.empty())")
assert "output_fences.resize(first_fence);" in composite
assert ".address = buffer_address," in composite
assert "nvmap.GetHandleAddress(layer.buffer_handle)" not in composite
for method, zero in (("GetProgressiveOffsets", "return {0, 0};"),
                     ("GetInterlacedOffsets", "return {0, 0, 0, 0};")):
    body = h264.split(f"H264::{method}", 1)[1].split("\n}", 1)[0]
    assert "pic_idx >= regs.surface_luma_offsets.size()" in body
    assert "pic_idx >= regs.surface_chroma_offsets.size()" in body
    assert zero in body

# Lichii #2627: only the container-lifetime fix is shared. Encore retains its own
# query reference accounting and Vulkan query algorithms.
assert "StableSlots<QueryType> slot_queries;" in query_stream
assert "std::deque<QueryType> slot_queries;" not in query_stream
assert "StableSlots<BankType> bank_pool;" in bank_base
assert "std::deque<BankType> bank_pool;" not in bank_base
for token in ("std::array<std::atomic<T*>, Segments> segments", "std::construct_at",
              "std::destroy_at", "std::launder"):
    assert token in stable_slots, token
assert "std::deque<SamplesQueryBank>&" not in vulkan_queries
assert "std::deque<TFBQueryBank>&" not in vulkan_queries
assert vulkan_queries.count("bank_pool.ReserveBank(") >= 2

print("PS5_LATE_UPSTREAM_FIXES_SOURCE_PASS alpha_ref_quantized=1 worker_stop_same_mutex=1 "
      "guest_bounds=3 query_storage_stable=1 console_unverified=1")
