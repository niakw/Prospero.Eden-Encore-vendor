// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <condition_variable>
#include <span>
#include <vector>
#include <boost/container/small_vector.hpp>
#include <queue>

#include "common/bit_field.h"
#include "common/common_types.h"
#include "common/scratch_buffer.h"
#include "video_core/engines/engine_interface.h"
#include "video_core/engines/puller.h"

namespace Core {
class System;
}

namespace Tegra {

namespace Control {
struct ChannelState;
}

class GPU;
class MemoryManager;

enum class SubmissionMode : u32 {
    IncreasingOld = 0,
    Increasing = 1,
    NonIncreasingOld = 2,
    NonIncreasing = 3,
    Inline = 4,
    IncreaseOnce = 5
};

// Note that, traditionally, methods are treated as 4-byte addressable locations, and hence
// their numbers are written down multiplied by 4 in Docs. Here we are not multiply by 4.
// So the values you see in docs might be multiplied by 4.
// Register documentation:
// https://github.com/NVIDIA/open-gpu-doc/blob/ab27fc22db5de0d02a4cabe08e555663b62db4d4/classes/host/cla26f.h
//
// Register Description (approx):
// https://github.com/NVIDIA/open-gpu-doc/blob/ab27fc22db5de0d02a4cabe08e555663b62db4d4/manuals/volta/gv100/dev_pbdma.ref.txt
enum class BufferMethods : u32 {
    BindObject = 0x0,
    Illegal = 0x1,
    Nop = 0x2,
    SemaphoreAddressHigh = 0x4,
    SemaphoreAddressLow = 0x5,
    SemaphoreSequencePayload = 0x6,
    SemaphoreOperation = 0x7,
    NonStallInterrupt = 0x8,
    WrcacheFlush = 0x9,
    MemOpA = 0xA,
    MemOpB = 0xB,
    MemOpC = 0xC,
    MemOpD = 0xD,
    RefCnt = 0x14,
    SemaphoreAcquire = 0x1A,
    SemaphoreRelease = 0x1B,
    SyncpointPayload = 0x1C,
    SyncpointOperation = 0x1D,
    WaitForIdle = 0x1E,
    CRCCheck = 0x1F,
    Yield = 0x20,
    NonPullerMethods = 0x40,
};

struct CommandListHeader {
    union {
        u64 raw;
        BitField<0, 40, GPUVAddr> addr;
        BitField<40, 1, u64> allow_flush;
        BitField<41, 1, u64> is_push_buffer;
        BitField<42, 21, u64> size;
        BitField<63, 1, u64> sync;
    };
};
static_assert(sizeof(CommandListHeader) == sizeof(u64), "CommandListHeader is incorrect size");

union CommandHeader {
    u32 argument;
    BitField<0, 13, u32> method;
    BitField<0, 24, u32> method_count_;
    BitField<13, 3, u32> subchannel;
    BitField<16, 13, u32> arg_count;
    BitField<16, 13, u32> method_count;
    BitField<29, 3, SubmissionMode> mode;
};
static_assert(std::is_standard_layout_v<CommandHeader>, "CommandHeader is not standard layout");
static_assert(sizeof(CommandHeader) == sizeof(u32), "CommandHeader has incorrect size!");

inline CommandHeader BuildCommandHeader(BufferMethods method, u32 arg_count, SubmissionMode mode) {
    CommandHeader result{};
    result.method.Assign(static_cast<u32>(method));
    result.arg_count.Assign(arg_count);
    result.mode.Assign(mode);
    return result;
}

// Host-only metadata for an admitted NVDRV FENCE_WAIT. It is never
// decoded from guest command words and cannot be forged by a pushbuffer.
struct NativeSyncpointWait {
    u32 id{};
    u32 threshold{};
    std::shared_ptr<const std::atomic<bool>> lease;
};

struct CommandList final {
    CommandList() = default;
    explicit CommandList(std::size_t size) : command_lists(size) {}
    explicit CommandList(boost::container::small_vector<CommandHeader, 512>&& prefetch_command_list_)
        : prefetch_command_list{std::move(prefetch_command_list_)} {}

    boost::container::small_vector<CommandListHeader, 512> command_lists;
    boost::container::small_vector<CommandHeader, 512> prefetch_command_list;
    std::optional<NativeSyncpointWait> native_syncpoint_wait;
    // Native NS2 command words as they existed at SubmitGPFIFO. Games are
    // allowed to refill their command rings after submission; execution must
    // not accidentally consume a later frame. Entries that were GPU-dirty at
    // submission stay invalid and keep the existing coherent live-read path.
    std::vector<CommandHeader> submitted_words;
    std::vector<std::size_t> submitted_offsets;
    std::vector<u8> submitted_valid;
    u64 snapshot_epoch{};
    // Host-only AS health token captured at NVDRV admission. Native queues
    // must not execute or publish completion after GSV revocation/GMMU poison.
    std::shared_ptr<const std::atomic<bool>> native_submission_lease;
};

/// @brief The DmaPusher class implements DMA submission to FIFOs, providing an area of memory that the
/// emulated app fills with commands and tells PFIFO to process. The pushbuffers are then assembled
/// into a "command stream" consisting of 32-bit words that make up "commands".
/// See https://envytools.readthedocs.io/en/latest/hw/fifo/dma-pusher.html#fifo-dma-pusher for
/// details on this implementation.
class DmaPusher final {
public:
    explicit DmaPusher(Core::System& system_, MemoryManager& memory_manager_, Control::ChannelState& channel_state_);
    ~DmaPusher();

    void Push(CommandList&& entries) {
        // A submission copied while an earlier CPU dependency was pending
        // may reach the GPU worker only after that dependency resumed.
        const bool stale_snapshot = entries.native_submission_lease &&
            !entries.command_lists.empty() &&
            entries.snapshot_epoch != NativeSnapshotEpoch();
        dma_pushbuffer.push(std::move(entries));
        native_snapshot_refresh_pending |= stale_snapshot;
    }

    void DispatchCalls();

    [[nodiscard]] bool CanDispatch() const noexcept {
        return ib_enable && !dma_pushbuffer.empty();
    }

    [[nodiscard]] bool HasPendingNativeAcquire() const noexcept {
        return native_interlist_fence || puller.HasPendingNativeAcquire() ||
               (!dma_pushbuffer.empty() && dma_pushbuffer.front().native_syncpoint_wait.has_value());
    }
    [[nodiscard]] bool ResumeNativeAcquire();
    [[nodiscard]] bool ResumeNativeInterlistFence();
    [[nodiscard]] bool HasCpuBlockedNativeAcquire() const {
        // NVDRV syncpoint waits are GPU timeline dependencies. Only an
        // Ampere semaphore acquire without an in-flight GPU producer needs
        // Present to return so the guest CPU can make progress.
        return puller.HasPendingNativeAcquire() &&
               !puller.PendingNativeAcquireHasGpuProducer(*this);
    }

    // Snapshot generation shared with NVDRV submission. A completed GPU
    // semaphore proves ordering, NOT immutability of command memory. Native
    // titles may populate commands after SubmitGPFIFO from CPU or GPU; every
    // resolved acquire must invalidate unread submit-time copies.
    [[nodiscard]] u64 NativeSnapshotEpoch() const noexcept {
        return native_snapshot_epoch.load(std::memory_order_acquire);
    }
    void NoteNativeAcquireResolved(bool gpu_produced) noexcept {
        // A GPU-produced release is also allowed to precede a GPU-written
        // command-list suffix. Its fence proves completion, not that the
        // earlier SubmitGPFIFO snapshot contains the new command words.
        // Keep the provenance argument for the native semaphore interface;
        // it must NOT authorize reuse of a stale command image.
        (void)gpu_produced;
        native_snapshot_epoch.fetch_add(1, std::memory_order_release);
        native_snapshot_refresh_pending = true;
        native_snapshot_resume_safe = false;
        if (native_using_snapshot)
            native_snapshot_restart = true;
    }

    // Fatal native GPU decode/retirement errors share one path: on PS5 it
    // latches the process-wide cause, wakes this channel's H:17 event, then
    // rethrows. Host builds retain the same fail-closed exception semantics.
    [[noreturn]] void FailNativeSubmission(const char* message);

    void BindSubchannel(Engines::EngineInterface* engine, u32 subchannel_id, Engines::EngineTypes engine_type) {
        subchannels[subchannel_id] = engine;
        subchannel_type[subchannel_id] = engine_type;
    }

    void BindRasterizer(VideoCore::RasterizerInterface* rasterizer);

private:
    static constexpr u32 non_puller_methods = 0x40;
    static constexpr u32 max_subchannels = 8;
    bool Step();
    void RefreshQueuedNativeSnapshots();
    void ProcessCommands(std::span<const CommandHeader> commands);
    // This header is only selected for the authenticated native NS2 source
    // graph. The cursor is an ABI field in BOTH core and video_core, even
    // when their individual TUs do not define PS5_NATIVE.
    std::size_t command_resume_offset{};

    // NVN2 can interrupt a register write with a non-contiguous called GPFIFO
    // entry, then resume the unfinished write at the address immediately
    // following the split entry. Keep that method state aside while the call
    // runs so its command header is never consumed as stale method data.
    struct ParkedMethod {
        u32 method;
        u32 subchannel;
        u32 method_count;
        bool non_incrementing;
        bool increment_once;
        GPUVAddr resume_address;
    };
    static constexpr std::size_t MaxParkedMethods = 16;
    void ResolveSplitMethod(GPUVAddr entry_address, bool park);
    [[nodiscard]] bool SplitResumesLater(const CommandList& list, std::size_t from) const;
    std::vector<ParkedMethod> parked_methods;
    GPUVAddr split_method_end{};

    void SetState(const CommandHeader& command_header);

    void CallMethod(u32 argument);
    void CallMultiMethod(const u32* base_start, u32 num_methods);

public:
    Common::ScratchBuffer<CommandHeader> command_headers; ///< Buffer for list of commands fetched at once

    struct CommandQueue : std::queue<CommandList> {
        template <typename Func>
        void ForEach(Func&& func) {
            for (auto& list : this->c) func(list);
        }
    };
    CommandQueue dma_pushbuffer; ///< Queue of command lists to be processed
    std::size_t dma_pushbuffer_subindex{};  ///< Index within a command list within the pushbuffer

    struct DmaState {
        u32 method;            ///< Current method
        u32 subchannel;        ///< Current subchannel
        u32 method_count;      ///< Current method count
        u32 length_pending;    ///< Large NI command length pending
        GPUVAddr dma_get;      ///< Currently read segment
        u64 dma_word_offset;   ///< Current word offset from address
        bool non_incrementing; ///< Current command's NI flag
        bool is_last_call;
    };

    Core::System& system;
    MemoryManager& memory_manager;
    Control::ChannelState& channel_state;

    DmaState dma_state{};
    std::array<Engines::EngineInterface*, max_subchannels> subchannels{};
    std::array<Engines::EngineTypes, max_subchannels> subchannel_type;

    Engines::Puller puller;
    std::mutex sync_mutex;
    std::condition_variable sync_cv;

    // A native backend fence may retire after its channel is removed. Keep
    // the completion state independently alive so the renderer callback never
    // dereferences a destroyed DmaPusher. Legacy NS1 keeps sync_mutex/sync_cv.
    struct NativeInterlistFenceState {
        std::atomic<bool> complete{false};
    };
    std::shared_ptr<NativeInterlistFenceState> native_interlist_fence;

    // Process-local command-fetch ownership. These fields affect only
    // authenticated native NS2 channels; NS1 keeps the historical live path.
    std::atomic<u64> native_snapshot_epoch{1};
    bool native_snapshot_resume_safe{};
    bool native_using_snapshot{};
    bool native_snapshot_restart{};
    bool native_snapshot_refresh_pending{};

    VideoCore::RasterizerInterface* rasterizer = nullptr;

    const bool ib_enable : 1 = true; ///< IB mode enabled
    bool dma_increment_once : 1 = false;
    bool signal_sync : 1 = false;
    bool synced : 1 = false;
};

} // namespace Tegra
