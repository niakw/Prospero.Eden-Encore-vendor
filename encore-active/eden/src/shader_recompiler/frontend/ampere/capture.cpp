// SPDX-License-Identifier: GPL-3.0-or-later
#include "shader_recompiler/frontend/ampere/capture.h"
#include <algorithm>
#include <array>
#include <cstring>
#ifdef PS5_NATIVE
#include <atomic>
#include <cstdio>
#include <mutex>
#endif
#include <exception>
#include <limits>
#include <utility>
#include "shader_recompiler/frontend/ampere/program_capture.h"
#include "shader_recompiler/frontend/ampere/translation_cache.h"
#include "shader_recompiler/stage.h"

namespace Shader::Ampere {
namespace {
constexpr u64 NativeHeaderBytes = 0x80;
constexpr std::size_t MaxwellHeaderBytes = 0x50;
constexpr u32 MaxCapturedInstructions = ProgramCaptureState::MaximumInstructions;
// The 1 MiB capture window and 0x80-byte header fit in u32 offsets.
static_assert(u64{MaxCapturedInstructions} * sizeof(Instruction) +
              NativeHeaderBytes <= std::numeric_limits<u32>::max());
constexpr std::size_t NativeShaderReadPage = 4096;
// Do not speculatively read a full guest allocation. A successful bounded
// read ahead may be reused only inside the same 4 KiB GPU page.
static_assert(NativeShaderReadPage % sizeof(Instruction) == 0);
#ifdef PS5_NATIVE
// Bounded distinct-motif trace for indirect-branch capture rejections. A
// rejected shader is retried every frame, so log each distinct motif once
// (at most eight motifs) and keep the total event count in the count field.
// The lock is taken only on the rejection path, never on a successful capture.
struct BrxTraceState {
    std::mutex mutex;
    std::array<u64, 8> seen{};
    u32 logged{};
    std::atomic<u32> events{};
};

u64 BrxRejectionFingerprint(const std::vector<Instruction>& native, u32 tag,
                            u32 indirect_count,
                            const std::array<u32, 5>& detail = {}) {
    u64 fingerprint = 1469598103934665603ULL;
    const auto mix = [&](u32 value) {
        fingerprint ^= value;
        fingerprint *= 1099511628211ULL;
    };
    mix(tag);
    mix(static_cast<u32>(native.size()));
    mix(indirect_count);
    for (const u32 value : detail) mix(value);
    std::size_t brx = 0;
    while (brx < native.size() && native[brx].Bits(0, 12) != 0x949 &&
           native[brx].Bits(0, 12) != 0x958)
        ++brx;
    const std::size_t begin = brx > 12 ? brx - 12 : 0;
    for (std::size_t i = begin; i <= brx && i < native.size(); ++i)
        for (const u32 word : native[i].words) mix(word);
    return fingerprint;
}

template <typename Log>
void TraceBrxRejectOnce(u64 fingerprint, Log&& log) {
    static BrxTraceState state;
    const u32 count = state.events.fetch_add(1, std::memory_order_relaxed) + 1;
    const std::scoped_lock lock{state.mutex};
    for (u32 i = 0; i < state.logged; ++i)
        if (state.seen[i] == fingerprint) return;
    if (state.logged >= state.seen.size()) return;
    state.seen[state.logged++] = fingerprint;
    log(count);
}

const char* BrxRejectReasonName(IndirectBranchRejectKind kind) {
    switch (kind) {
    case IndirectBranchRejectKind::SourceShape: return "source-shape";
    case IndirectBranchRejectKind::BranchCount: return "branch-count";
    case IndirectBranchRejectKind::PcBase: return "pc-base";
    case IndirectBranchRejectKind::TableBounds: return "table-bounds";
    case IndirectBranchRejectKind::CbufMissing: return "cbuf-missing";
    case IndirectBranchRejectKind::ValueBelowOrigin: return "value-below-origin";
    case IndirectBranchRejectKind::ValueMisaligned: return "value-misaligned";
    case IndirectBranchRejectKind::TargetOutOfCapture:
        return "target-out-of-capture";
    case IndirectBranchRejectKind::TailUnmapped: return "tail-unmapped";
    case IndirectBranchRejectKind::TailUntrackedBranch: return "tail-brx";
    case IndirectBranchRejectKind::TailInvalidBranch:
        return "tail-invalid-branch";
    case IndirectBranchRejectKind::TailNoTerminator:
        return "tail-no-terminator";
    case IndirectBranchRejectKind::CbufChanged: return "cbuf-changed";
    case IndirectBranchRejectKind::Exception: return "exception";
    case IndirectBranchRejectKind::PlanShape: return "plan-shape";
    case IndirectBranchRejectKind::MotifMismatch: return "motif-mismatch";
    case IndirectBranchRejectKind::PlanMismatch: return "plan-mismatch";
    case IndirectBranchRejectKind::None: return "none";
    }
    return "unknown";
}
#endif
} // namespace

NativeCaptureResult CaptureNativeShader(
    u64 gpu_base, u32 stage, GuestShaderRead read, void* context,
    NativeTranslationCache* cache, bool compute,
    GuestCbufRead read_cbuf, void* cbuf_context) {
    NativeCaptureResult result;
    // The graphics SPH is never borrowed for compute. Stage identities
    // and mapped read boundaries remain distinct across both paths.
    // Task and Mesh append exactly two graphics stage IDs after VertexA
    // in the reviewed Shader::Stage ABI. No open-ended stage admission.
    constexpr u32 last_native_graphics_stage =
        static_cast<u32>(Shader::Stage::VertexA) + 2U;
    if (compute ? stage != static_cast<u32>(Shader::Stage::Compute)
                : stage > last_native_graphics_stage ||
                  stage == static_cast<u32>(Shader::Stage::Compute))
        return result;
    const u32 header_bytes = compute ? 0U : static_cast<u32>(NativeHeaderBytes);
    // Only the first native word must fit at admission. Later branches and
    // sparse shader pages are validated individually during their actual
    // reads; a short shader near the 49-bit ceiling is still legitimate.
    if (!read || !NativeGpuRange49(
            gpu_base, header_bytes + sizeof(Instruction)))
        return result;

    // Every guest GPU read can fail concurrently with an unmap. Capture
    // must report Unmapped, not propagate exceptions to the GPU worker.
    const auto checked_read = [&](u64 address, void* dest, std::size_t bytes) {
        if (!NativeGpuRange49(address,bytes))
            return false;
        try {
            return read(context, address, dest, bytes);
        } catch (const std::exception&) {
            return false;
        }
    };
    std::array<u8, NativeHeaderBytes> header{};
    if (!compute && !checked_read(gpu_base, header.data(), header.size())) {
        result.status = NativeCaptureStatus::Unmapped;
        return result;
    }

    // No speculative read of entire sparse guest shader allocations. Each
    // 16-byte instruction is independently mapping-checked by the reader.
    std::vector<u8> source;
    // Admit all 65536 source instructions, but do not allocate a megabyte
    // for the typical short shader before the first actual GPU read.
    source.reserve(4096 * sizeof(Instruction));
    ProgramCaptureState capture;
    std::vector<Instruction> native;
    native.reserve(4096);
    bool saw_indirect = false;
    std::array<u8, NativeShaderReadPage> page{};
    u64 page_start{};
    std::size_t page_bytes{};
    bool read_ahead_unavailable = false;
    for (u32 index = 0; index < MaxCapturedInstructions; ++index) {
        std::array<u8, sizeof(Instruction)> bytes{};
        const u64 addr = gpu_base + header_bytes + u64{index} * sizeof(Instruction);
        // Preserve one-instruction reads for short programs. Beyond the first
        // two instructions, cache a successfully mapped span within one GPU
        // page. The same callback still performs the memory coherency and
        // mapping checks; failed prefetch is NEVER a mapping fault.
        bool fetched = false;
        if (page_bytes && addr >= page_start &&
            addr - page_start <= page_bytes &&
            sizeof(Instruction) <= page_bytes - (addr - page_start)) {
            const auto offset = static_cast<std::size_t>(addr - page_start);
            std::memcpy(bytes.data(), page.data() + offset, bytes.size());
            fetched = true;
        }
        if (!fetched && index >= 2 && !read_ahead_unavailable) {
            const auto page_remaining =
                NativeShaderReadPage - static_cast<std::size_t>(
                    addr & (NativeShaderReadPage - 1));
            const auto shader_remaining =
                std::size_t{MaxCapturedInstructions - index} * sizeof(Instruction);
            const auto batch = (std::min)(page_remaining, shader_remaining);
            const auto aligned_batch = batch - batch % sizeof(Instruction);
            if (aligned_batch >= 4 * sizeof(Instruction)) {
                if (checked_read(addr, page.data(), aligned_batch)) {
                    page_start = addr;
                    page_bytes = aligned_batch;
                    std::memcpy(bytes.data(), page.data(), bytes.size());
                    fetched = true;
                } else {
                    // Mapping may end inside this page, or the reader may
                    // reject bulk operations. Avoid repeating failed probes.
                    read_ahead_unavailable = true;
                    page_bytes = 0;
                }
            }
            // A short tail at a page boundary is NOT a failed bulk read:
            // retry from the next page after its 16-byte checked reads.
        }
        if (!fetched && !checked_read(addr, bytes.data(), bytes.size())) {
            result.status = NativeCaptureStatus::Unmapped;
            result.first_error_offset = header_bytes + index * static_cast<u32>(sizeof(Instruction));
            return result;
        }
        Instruction inst{};
        for (u32 w = 0; w < 4; ++w) {
            for (u32 b = 0; b < 4; ++b)
                inst.words[w] |= u32{bytes[w * 4 + b]} << (8 * b);
        }
        // BRX and BRXU both use computed native-PC targets. The Maxwell
        // CFG reads their guest CBUF table as Maxwell addresses, which is
        // invalid without a complete native-PC -> Maxwell-PC remap AND a
        // matching shader-visible index transform. Do not publish a partial
        // linear shader or silently accept uniform BRXU either.
        const u32 opcode = inst.Bits(0, 12);
        if ((opcode == 0x949 || opcode == 0x958) && !read_cbuf) {
            result.status = NativeCaptureStatus::UnresolvedIndirectBranch;
            result.first_error_offset = header_bytes + index * static_cast<u32>(sizeof(Instruction));
            result.failed_lowering_instruction = inst.words;
            return result;
        }
        saw_indirect |= opcode == 0x949 || opcode == 0x958;
        const auto observed = capture.Observe(inst, index);
        if (observed == ProgramCaptureState::Result::InvalidTarget) {
            result.status = NativeCaptureStatus::InvalidBranch;
            result.first_error_offset = header_bytes + index * static_cast<u32>(sizeof(Instruction));
            result.failed_lowering_instruction = inst.words;
            return result;
        }
        native.push_back(inst);
        source.insert(source.end(), bytes.begin(), bytes.end());
        if (observed != ProgramCaptureState::Result::Complete) continue;

        result.captured_native_bytes = static_cast<u32>(source.size());
        const auto maxwell_header =
            std::span<const u8>{header.data(), MaxwellHeaderBytes};
        // LEPC has the same native 16-byte instruction PC in every
        // graphics stage. The GMMU callback authenticates the original
        // shader header and each code word BEFORE translation; Maxwell's
        // relocated 8-byte PC must never stand in for this guest address.
        // No LEPC -> no address-dependent image/cache identity: identical
        // shaders captured at different VAs can still share a translation.
        const auto code_address_for = [&](std::span<const Instruction> program)
            -> std::optional<u64> {
            if (compute || !std::ranges::any_of(program, [](const auto& insn) {
                    return insn.Bits(0, 12) == 0x34e;
                }))
                return std::nullopt;
            return gpu_base + header_bytes; // validated by checked_read
        };
        try {
            if (saw_indirect) {
                // BRX targets can jump beyond the first EXIT. Recover the
                // exact bytes through the same bounded, mapping-checked GMMU
                // reader, and authenticate every CBUF word twice.
                const auto read_instruction = [&](u32 native_index)
                    -> std::optional<Instruction> {
                    if (native_index >= MaxCapturedInstructions)
                        return {};
                    std::array<u8, sizeof(Instruction)> raw{};
                    const u64 location = gpu_base + header_bytes +
                                         u64{native_index} * sizeof(Instruction);
                    if (!checked_read(location, raw.data(), raw.size()))
                        return {};
                    Instruction decoded{};
                    for (u32 word = 0; word < 4; ++word)
                        for (u32 byte = 0; byte < 4; ++byte)
                            decoded.words[word] |= u32{raw[word*4+byte]} << (byte*8);
                    return decoded;
                };
                const auto checked_cbuf = [&](u32 bank, u32 offset)
                    -> std::optional<u32> {
                    try {
                        return read_cbuf(cbuf_context,bank,offset);
                    } catch (const std::exception&) {
                        return {};
                    }
                };
                const auto indirect_failure_instruction =
                    [&](std::span<const Instruction> program)
                    -> std::array<u32, 4> {
                    for (const auto& instruction : program) {
                        const u32 instruction_opcode = instruction.Bits(0, 12);
                        if (instruction_opcode == 0x949 || instruction_opcode == 0x958)
                            return instruction.words;
                    }
                    return inst.words;
                };
                // The BRX encoding fixes the table base: a computed PC
                // base of 0 addresses code offsets, while -0x80 addresses
                // offsets that include the graphics header. Never guess
                // between both interpretations from CBUF values; a shader
                // whose branches disagree on that base fails closed.
                const auto tracked_branches = TrackCaptureIndirectBranches(native);
                const bool tracked_ok = !tracked_branches.empty() &&
                    std::ranges::all_of(tracked_branches, [&](const auto& branch) {
                        return branch.pc_base == tracked_branches.front().pc_base;
                    });
                const s64 pc_base = tracked_ok
                    ? tracked_branches.front().pc_base : s64{1};
                const bool header_origin = pc_base == -s64{0x80};
                if (!tracked_ok || (pc_base != 0 && !header_origin) ||
                    (compute && header_origin)) {
#ifdef PS5_NATIVE
                    {
                        std::size_t brx = 0;
                        while (brx < native.size() &&
                               native[brx].Bits(0, 12) != 0x949 &&
                               native[brx].Bits(0, 12) != 0x958)
                            ++brx;
                        const std::size_t begin = brx > 12 ? brx - 12 : 0;
                        TraceBrxRejectOnce(
                            BrxRejectionFingerprint(native, 1,
                                                    static_cast<u32>(tracked_branches.size())),
                            [&](u32 count) {
                                std::fprintf(stderr,
                                    "EDEN_NS2_BRX_TRACK_REJECT count=%u native=%zu brx=%zu tracked=%zu\n",
                                    count, native.size(), brx, tracked_branches.size());
                                for (std::size_t k = begin;
                                     k <= brx && k < native.size(); ++k)
                                    std::fprintf(stderr,
                                        "EDEN_NS2_BRX_TRACK_INSN pos=%zu words=%08X,%08X,%08X,%08X\n",
                                        k, native[k].words[0], native[k].words[1],
                                        native[k].words[2], native[k].words[3]);
                                std::fflush(stderr);
                            });
                    }
#endif
                    result.status =
                        NativeCaptureStatus::UnresolvedIndirectBranch;
                    result.first_error_offset = header_bytes +
                        index * static_cast<u32>(sizeof(Instruction));
                    result.failed_lowering_instruction =
                        indirect_failure_instruction(native);
                    return result;
                }
                const auto origin = header_origin
                    ? CaptureIndirectValueOrigin::GraphicsHeader
                    : CaptureIndirectValueOrigin::NativeCode;
                auto candidate_code = native;
                auto candidate_state = capture;
                IndirectBranchRejection resolve_rejection{};
                auto resolved = ResolveCaptureIndirectBranchesChecked(
                    candidate_code, candidate_state, origin,
                    read_instruction, checked_cbuf, &resolve_rejection);
                if (!resolved) {
#ifdef PS5_NATIVE
                    TraceBrxRejectOnce(
                        BrxRejectionFingerprint(
                            native, 2,
                            static_cast<u32>(tracked_branches.size()),
                            std::array<u32, 5>{
                                static_cast<u32>(resolve_rejection.kind),
                                resolve_rejection.branch,
                                resolve_rejection.entry,
                                resolve_rejection.value,
                                resolve_rejection.target}),
                        [&](u32 count) {
                            std::fprintf(stderr,
                                "EDEN_NS2_BRX_RESOLVE_REJECT count=%u native=%zu "
                                "branches=%zu reason=%s branch=%d bank=%u "
                                "offset=0x%04X entry=%d value=0x%08X target=%d\n",
                                count, native.size(), tracked_branches.size(),
                                BrxRejectReasonName(resolve_rejection.kind),
                                static_cast<s32>(resolve_rejection.branch),
                                resolve_rejection.bank,
                                resolve_rejection.offset,
                                static_cast<s32>(resolve_rejection.entry),
                                resolve_rejection.value,
                                static_cast<s32>(resolve_rejection.target));
                            std::fflush(stderr);
                        });
#endif
                    result.status =
                        NativeCaptureStatus::UnresolvedIndirectBranch;
                    result.first_error_offset = header_bytes +
                        index * static_cast<u32>(sizeof(Instruction));
                    result.failed_lowering_instruction =
                        indirect_failure_instruction(native);
                    return result;
                }
                native = std::move(candidate_code);
                IndirectBranchRejection plan_rejection{};
                const auto plans = MakeNativeIndirectBranchPlans(
                    *resolved, native, &plan_rejection);
                if (!plans) {
#ifdef PS5_NATIVE
                    TraceBrxRejectOnce(
                        BrxRejectionFingerprint(
                            native, 3,
                            static_cast<u32>(tracked_branches.size()),
                            std::array<u32, 5>{
                                static_cast<u32>(plan_rejection.kind),
                                plan_rejection.branch,
                                plan_rejection.entry,
                                plan_rejection.value,
                                plan_rejection.target}),
                        [&](u32 count) {
                            std::fprintf(stderr,
                                "EDEN_NS2_BRX_PLAN_REJECT count=%u native=%zu "
                                "branches=%zu reason=%s branch=%d bank=%u "
                                "offset=0x%04X entry=%d value=0x%08X target=%d\n",
                                count, native.size(), tracked_branches.size(),
                                BrxRejectReasonName(plan_rejection.kind),
                                static_cast<s32>(plan_rejection.branch),
                                plan_rejection.bank, plan_rejection.offset,
                                static_cast<s32>(plan_rejection.entry),
                                plan_rejection.value,
                                static_cast<s32>(plan_rejection.target));
                            std::fflush(stderr);
                        });
#endif
                    result.status = NativeCaptureStatus::UnresolvedIndirectBranch;
                    result.first_error_offset =
                        header_bytes + index * static_cast<u32>(sizeof(Instruction));
                    result.failed_lowering_instruction =
                        indirect_failure_instruction(native);
                    return result;
                }
                source.clear();
                for (const auto& instruction : native)
                    for (u32 word : instruction.words)
                        for (u32 byte = 0; byte < 4; ++byte)
                            source.push_back(static_cast<u8>(word >> (byte * 8)));
                result.captured_native_bytes = static_cast<u32>(source.size());
                // Do not reuse the shader-only LRU for a CBUF-dependent
                // program. The complete native table contents are part of
                // the image key and are revalidated before publication.
                result.image = BuildMaxwellShaderImage(
                    maxwell_header, source, stage, *plans,
                    code_address_for(native));
                CaptureIndirectTranslateDiagnostic translate_diag{};
                const bool image_ready = result.image.Ready();
                const bool targets_ready = image_ready &&
                    TranslateCaptureIndirectTargets(
                        *resolved, result.image, origin, 0x80, &translate_diag);
                if (!image_ready || !targets_ready) {
#ifdef PS5_NATIVE
                    std::array<u32, 4> failed_words{};
                    const u32 failed = result.image.failed_native_offset;
                    if (!image_ready && failed % sizeof(Instruction) == 0 &&
                        failed / sizeof(Instruction) < native.size()) {
                        const auto& words = native[failed / sizeof(Instruction)].words;
                        failed_words = {words[0], words[1], words[2], words[3]};
                    }
                    u32 diag_hash = 2166136261U;
                    const auto mix = [&](u32 value) {
                        diag_hash ^= value;
                        diag_hash *= 16777619U;
                    };
                    mix(image_ready ? 2U : 1U);
                    mix(static_cast<u32>(result.image.status));
                    mix(static_cast<u32>(result.image.lowering_status));
                    mix(failed);
                    mix(static_cast<u32>(translate_diag.branch));
                    mix(static_cast<u32>(translate_diag.entry));
                    mix(translate_diag.value);
                    mix(translate_diag.native_offset);
                    mix(static_cast<u32>(translate_diag.maxwell_offset));
                    for (const char* p = translate_diag.check; *p; ++p)
                        mix(static_cast<u8>(*p));
                    for (const u32 word : failed_words) mix(word);
                    const int reason_length = static_cast<int>((std::min)(
                        result.image.lowering_reason.size(), std::size_t{64}));
                    const char* const reason_data =
                        reason_length ? result.image.lowering_reason.data() : "";
                    TraceBrxRejectOnce(
                        BrxRejectionFingerprint(
                            native, 4,
                            static_cast<u32>(resolved->tables.size()),
                            std::array<u32, 5>{
                                image_ready ? 2U : 1U,
                                static_cast<u32>(result.image.status),
                                static_cast<u32>(result.image.lowering_status),
                                failed, diag_hash}),
                        [&](u32 count) {
                            std::fprintf(stderr,
                                "EDEN_NS2_BRX_TRANSLATE_REJECT count=%u "
                                "native=%zu bytes=%u branches=%zu base=0x%llx "
                                "step=%s check=%s image=%u lowering=%u "
                                "failed_offset=%u words=%08X,%08X,%08X,%08X "
                                "branch=%d entry=%d value=0x%08X "
                                "native_offset=%u maxwell=%u reason=%.*s\n",
                                count, native.size(),
                                result.captured_native_bytes,
                                resolved->tables.size(),
                                static_cast<unsigned long long>(gpu_base + header_bytes),
                                image_ready ? "targets" : "image",
                                image_ready ? translate_diag.check : "lowering",
                                static_cast<u32>(result.image.status),
                                static_cast<u32>(result.image.lowering_status),
                                failed, failed_words[0], failed_words[1],
                                failed_words[2], failed_words[3],
                                static_cast<s32>(translate_diag.branch),
                                static_cast<s32>(translate_diag.entry),
                                translate_diag.value,
                                translate_diag.native_offset,
                                static_cast<u32>(translate_diag.maxwell_offset),
                                reason_length, reason_data);
                            std::fflush(stderr);
                        });
#endif
                    result.status = NativeCaptureStatus::TranslationFailed;
                    result.image = {};
                    result.failed_lowering_instruction =
                        indirect_failure_instruction(native);
                    return result;
                }
                // A 4-KiB read-ahead cannot prove that the source bytes
                // stayed unchanged while CBUF tables and later shader blocks
                // were read. Compare every native instruction again through
                // the mapped GMMU callback before publishing this image.
                // This applies only to BRX (not the established NS1 path).
                for (u32 native_index = 0; native_index < native.size();
                     ++native_index) {
                    const auto current = read_instruction(native_index);
                    if (!current) {
                        result.first_error_offset = header_bytes +
                            native_index * static_cast<u32>(sizeof(Instruction));
                        result.status = NativeCaptureStatus::Unmapped;
                        result.image = {};
                        return result;
                    }
                    if (current->words != native[native_index].words) {
                        result.first_error_offset = header_bytes +
                            native_index * static_cast<u32>(sizeof(Instruction));
                        result.status = NativeCaptureStatus::TranslationFailed;
                        result.image = {};
                        return result;
                    }
                }
                if (!compute) {
                    std::array<u8, NativeHeaderBytes> live_header{};
                    if (!checked_read(gpu_base, live_header.data(),
                                      live_header.size())) {
                        result.status = NativeCaptureStatus::Unmapped;
                        result.image = {};
                        return result;
                    }
                    if (live_header != header) {
                        result.status = NativeCaptureStatus::TranslationFailed;
                        result.image = {};
                        return result;
                    }
                }
                // Read CBUF last, after the source/header recheck, so a
                // source mutation cannot leave a valid key for stale tables.
                for (const auto& table : resolved->tables)
                    for (u32 entry = 0; entry < table.values.size(); ++entry) {
                        const auto current = checked_cbuf(
                            table.cbuf_index, table.cbuf_offset + entry * 4);
                        if (!current || *current != table.values[entry]) {
#ifdef PS5_NATIVE
                            const auto kind = !current
                                ? IndirectBranchRejectKind::CbufMissing
                                : IndirectBranchRejectKind::CbufChanged;
                            TraceBrxRejectOnce(
                                BrxRejectionFingerprint(
                                    native, 2,
                                    static_cast<u32>(tracked_branches.size()),
                                    std::array<u32, 5>{
                                        static_cast<u32>(kind), table.branch,
                                        entry, current.value_or(0), 0}),
                                [&](u32 count) {
                                    std::fprintf(stderr,
                                        "EDEN_NS2_BRX_RESOLVE_REJECT count=%u "
                                        "native=%zu branches=%zu reason=%s "
                                        "branch=%d bank=%u offset=0x%04X "
                                        "entry=%d value=0x%08X target=-1\n",
                                        count, native.size(),
                                        tracked_branches.size(),
                                        BrxRejectReasonName(kind),
                                        static_cast<s32>(table.branch),
                                        table.cbuf_index, table.cbuf_offset,
                                        static_cast<s32>(entry),
                                        current.value_or(0));
                                    std::fflush(stderr);
                                });
#endif
                            result.status = NativeCaptureStatus::UnresolvedIndirectBranch;
                            result.image = {};
                            result.failed_lowering_instruction =
                                indirect_failure_instruction(native);
                            return result;
                        }
                    }
            } else {
                result.image = cache
                    ? cache->GetOrTranslate(
                          maxwell_header, source, stage, code_address_for(native))
                    : BuildMaxwellShaderImage(
                          maxwell_header, source, stage, {},
                          code_address_for(native));
            }
        } catch (const std::exception&) {
            // Failed allocation/cache/lowering is a capture failure, not a
            // partially valid module or an uncaught GPU worker exception.
            result.image = {};
            result.status = NativeCaptureStatus::TranslationFailed;
            result.first_error_offset = header_bytes +
                                        result.captured_native_bytes;
            return result;
        }
        if (!result.image.Ready()) {
            result.status = NativeCaptureStatus::TranslationFailed;
            result.first_error_offset = header_bytes + static_cast<u32>(
                (std::min)(u64{result.image.failed_native_offset},
                           u64{std::numeric_limits<u32>::max() - header_bytes}));
            const u32 failed = result.image.failed_native_offset;
            if (result.image.status == MaxwellImageStatus::LoweringFailed &&
                failed % sizeof(Instruction) == 0 &&
                failed / sizeof(Instruction) < native.size()) {
                const auto& words = native[failed / sizeof(Instruction)].words;
                result.failed_lowering_instruction =
                    std::array<u32, 4>{words[0], words[1], words[2], words[3]};
            }
            return result;
        }
        // LowerReviewedToMaxwell finishes only at a closed terminator with
        // every branch, call and indirect target already covered, so it can
        // stop before the end of a speculative read-ahead batch. Expose
        // only the lowered translation unit: revalidation, source matching
        // and caching must never require unreachable trailing bytes, which
        // can be unmapped or reused by another shader. A zero or oversized
        // consumed length is still an invalid lowering.
        if (result.image.consumed_native_bytes == 0 ||
            result.image.consumed_native_bytes > result.captured_native_bytes) {
            result.status = NativeCaptureStatus::TranslationFailed;
            result.first_error_offset =
                header_bytes + result.image.consumed_native_bytes;
            result.image = {};
            return result;
        }
        if (result.image.consumed_native_bytes < result.captured_native_bytes) {
            result.captured_native_bytes = result.image.consumed_native_bytes;
            source.resize(result.captured_native_bytes);
        }
        if (!saw_indirect) {
            // The first two instructions were read separately, but the
            // remainder may have come from speculative page batches. A guest
            // can rewrite the same mapped VA while the translation cache
            // compiles. Reauthenticate the EXACT original native instruction
            // bytes before exposing any shader key or Vulkan pipeline.
            // BRX has a stricter source+CBUF replay above.
            std::array<u8, NativeShaderReadPage> verify{};
            for (std::size_t offset = 0; offset < source.size();) {
                const u64 address = gpu_base + header_bytes + offset;
                const std::size_t remaining_in_page =
                    NativeShaderReadPage - static_cast<std::size_t>(
                        address & (NativeShaderReadPage - 1));
                std::size_t bytes = (std::min)(
                    remaining_in_page, source.size() - offset);
                bytes -= bytes % sizeof(Instruction);
                // An unaligned guest code start can cross a page in one
                // 16-byte instruction; the checked GMMU callback owns the
                // corresponding full-span proof.
                if (!bytes) bytes = sizeof(Instruction);
                const auto mismatch = [&](std::size_t at, std::size_t length) {
                    return at > source.size() || length > source.size() - at ||
                           std::memcmp(source.data() + at, verify.data(), length) != 0;
                };
                if (checked_read(address, verify.data(), bytes)) {
                    if (mismatch(offset, bytes)) {
                        result.status = NativeCaptureStatus::TranslationFailed;
                        result.first_error_offset = header_bytes +
                            static_cast<u32>(offset);
                        result.image = {};
                        return result;
                    }
                } else {
                    // A page-batch rejection is not proof of a missing
                    // instruction. Some guest readers only accept 16 bytes.
                    // Recheck each exact word rather than refusing a valid
                    // shader or trusting data not successfully re-read.
                    for (std::size_t part = 0; part < bytes;
                         part += sizeof(Instruction)) {
                        if (!checked_read(address + part, verify.data(),
                                          sizeof(Instruction))) {
                            result.status = NativeCaptureStatus::Unmapped;
                            result.first_error_offset = header_bytes +
                                static_cast<u32>(offset + part);
                            result.image = {};
                            return result;
                        }
                        if (mismatch(offset + part, sizeof(Instruction))) {
                            result.status = NativeCaptureStatus::TranslationFailed;
                            result.first_error_offset = header_bytes +
                                static_cast<u32>(offset + part);
                            result.image = {};
                            return result;
                        }
                    }
                }
                offset += bytes;
            }
            if (!compute) {
                std::array<u8, NativeHeaderBytes> latest_header{};
                if (!checked_read(gpu_base, latest_header.data(),
                                  latest_header.size())) {
                    result.status = NativeCaptureStatus::Unmapped;
                    result.first_error_offset = 0;
                    result.image = {};
                    return result;
                }
                if (latest_header != header) {
                    result.status = NativeCaptureStatus::TranslationFailed;
                    result.first_error_offset = 0;
                    result.image = {};
                    return result;
                }
            }
        }
        result.status = NativeCaptureStatus::Ready;
        // Keep the verified guest Compute bytes across SPIR-V compilation
        // and Vulkan descriptor staging. Move, never duplicate, the bounded
        // (at most 64-KiB) shader capture into its dispatch-local owner.
        if (compute) result.captured_compute_bytes = std::move(source);
        return result;
    }
    result.status = NativeCaptureStatus::NoTerminator;
    result.captured_native_bytes = static_cast<u32>(source.size());
    return result;
}

bool NativeCaptureResult::ComputeSourceMatches(
    u64 code_address, GuestShaderRead read, void* context) const {
    // The image can already have been moved to the real SPIR-V compiler.
    // The immutable source and checked capture status remain owned here.
    if (status != NativeCaptureStatus::Ready || !read ||
        captured_compute_bytes.empty() ||
        captured_compute_bytes.size() != captured_native_bytes ||
        captured_compute_bytes.size() >
            MaxCapturedInstructions * sizeof(Instruction) ||
        !NativeGpuRange49(code_address, captured_compute_bytes.size()))
        return false;
    std::array<u8, NativeShaderReadPage> scratch{};
    const auto safe_read = [&](u64 address, void* dst, std::size_t bytes) {
        if (!NativeGpuRange49(address, bytes)) return false;
        try {
            return read(context, address, dst, bytes);
        } catch (...) {
            return false;
        }
    };
    const auto matches = [&](std::size_t offset, std::size_t size) {
        return offset <= captured_compute_bytes.size() &&
               size <= captured_compute_bytes.size() - offset &&
               std::memcmp(captured_compute_bytes.data() + offset,
                           scratch.data(), size) == 0;
    };
    for (std::size_t offset = 0; offset < captured_compute_bytes.size();) {
        const u64 address = code_address + offset;
        std::size_t bytes = (std::min)(
            NativeShaderReadPage - static_cast<std::size_t>(
                address & (NativeShaderReadPage - 1)),
            captured_compute_bytes.size() - offset);
        bytes -= bytes % sizeof(Instruction);
        if (!bytes) bytes = sizeof(Instruction);
        if (safe_read(address, scratch.data(), bytes)) {
            if (!matches(offset, bytes)) return false;
        } else {
            // Preserve legitimate exact-instruction readers and reject
            // any unmapped/changed word without trusting speculative bulk.
            for (std::size_t part = 0; part < bytes;
                 part += sizeof(Instruction)) {
                if (!safe_read(address + part, scratch.data(),
                               sizeof(Instruction)) ||
                    !matches(offset + part, sizeof(Instruction)))
                    return false;
            }
        }
        offset += bytes;
    }
    return true;
}

NativeCaptureResult CaptureNativeGraphicsShader(
    u64 gpu_base, u32 stage, GuestShaderRead read, void* context,
    NativeTranslationCache* cache) {
    return CaptureNativeShader(gpu_base, stage, read, context, cache, false,
                               nullptr, nullptr);
}

NativeCaptureResult CaptureNativeGraphicsShaderChecked(
    u64 gpu_base, u32 stage, GuestShaderRead read, void* context,
    GuestCbufRead read_cbuf, void* cbuf_context,
    NativeTranslationCache* cache) {
    if (!read_cbuf) return {};
    return CaptureNativeShader(gpu_base, stage, read, context, cache, false,
                               read_cbuf, cbuf_context);
}

NativeCaptureResult CaptureNativeComputeShader(
    u64 gpu_program_address, GuestShaderRead read, void* context,
    NativeTranslationCache* cache) {
    return CaptureNativeShader(gpu_program_address,
        static_cast<u32>(Shader::Stage::Compute), read, context, cache, true,
        nullptr, nullptr);
}

NativeCaptureResult CaptureNativeComputeShaderChecked(
    u64 gpu_program_address, GuestShaderRead read, void* context,
    GuestCbufRead read_cbuf, void* cbuf_context,
    NativeTranslationCache* cache) {
    if (!read_cbuf) return {};
    return CaptureNativeShader(gpu_program_address,
        static_cast<u32>(Shader::Stage::Compute), read, context, cache, true,
        read_cbuf, cbuf_context);
}
} // namespace Shader::Ampere
