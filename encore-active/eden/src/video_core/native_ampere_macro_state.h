// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Standalone per-GPU-channel native MME upload/execution state. Unlike the
// Switch 1 macro engine it stores TU104 96-bit instructions and 0xC00 DRAM.
// No API here binds Ampere 3D to a legacy Maxwell renderer.
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>
#include "video_core/macro_turing.h"

namespace Tegra {
// A C797 macro may emit CBUF data, then DMA_READ the same guest bytes
// before its GPU methods can safely commit. Model only those pending CBUF
// writes here: never publish memory or descriptor/cache state on a rejected
// macro. The real Maxwell3D::ProcessCBData remains the sole commit owner.
class NativeMmeCbufWriteOverlay final {
public:
    using Word = std::uint32_t;
    template<class Read>
    void StageIfCbufData(Word method, Word value, Word data_start,
                         Word size_reg, Word address_high_reg, Word address_low_reg,
                         Word offset_reg, const Read& read) {
        if (method < data_start || method - data_start >= 16) return;
        const Word offset = read(offset_reg);
        const Word size = read(size_reg);
        // Maxwell3D::ProcessCBMultiData clips to complete words inside the
        // declared CBUF size, but always advances its register cursor.
        if (offset > size || size - offset < sizeof(Word)) return;
        const std::uint64_t base =
            (std::uint64_t{read(address_high_reg)} << 32) | read(address_low_reg);
        if (!base || base > UINT64_MAX - std::uint64_t{offset} - 3) return;
        StageWord(base + offset, value);
    }

    void Apply(std::uint64_t address, std::span<Word> data) const {
        if (patches.empty()) return;
        for (std::size_t i = 0; i < data.size(); ++i) {
            Word value = data[i];
            for (unsigned byte = 0; byte < sizeof(Word); ++byte) {
                const std::uint64_t at = address + i * sizeof(Word) + byte;
                const auto patch = patches.find(at & ~std::uint64_t{3});
                if (patch == patches.end()) continue;
                const unsigned lane = static_cast<unsigned>(at & 3);
                if (!(patch->second.valid & (1U << lane))) continue;
                const Word mask = Word{0xff} << (byte * 8);
                const Word replacement = ((patch->second.value >> (lane * 8)) & 0xffU)
                                         << (byte * 8);
                value = (value & ~mask) | replacement;
            }
            data[i] = value;
        }
    }

private:
    struct Patch {
        Word value{};
        std::uint8_t valid{};
    };
    void StageWord(std::uint64_t address, Word value) {
        // CBUF offsets are normally aligned, but hardware accepts byte
        // offsets: a four-byte write may span two DMA-read words.
        for (unsigned byte = 0; byte < sizeof(Word); ++byte) {
            const std::uint64_t at = address + byte;
            auto& patch = patches[at & ~std::uint64_t{3}];
            const unsigned lane = static_cast<unsigned>(at & 3);
            const Word mask = Word{0xff} << (lane * 8);
            patch.value = (patch.value & ~mask) |
                          (((value >> (byte * 8)) & 0xffU) << (lane * 8));
            patch.valid |= static_cast<std::uint8_t>(1U << lane);
        }
    }
    std::unordered_map<std::uint64_t, Patch> patches;
};

class NativeAmpereMacroState final {
public:
    using Word=std::uint32_t;
    using Result=TuringMacroInterpreter::Result;
    using DataRam=TuringMacroInterpreter::DataRam;

    // Maxwell3D's native method handlers have register side effects BEFORE
    // the next TU104 MME_READ. The actual calls below are deferred until
    // validation, so project only their scalar register effects here.
    // Code RAM, CBUF memory writes and GPU submissions remain uncommitted.
    struct Native3DReadbackMethods {
        Word macro_bind{};
        Word macro_bind_cursor{};
        Word code_upload{};
        Word code_upload_cursor{};
        Word firmware_call4{};
        Word firmware_scratch0{};
        Word cb_data_start{};
        Word cb_data_offset{};
    };
    template<class Read, class StageWrite>
    static void ProjectNative3DRegisterEffects(
        const Native3DReadbackMethods& methods, Word emitted_method,
        const Read& stage_read, const StageWrite& stage_write) {
        if (emitted_method == methods.macro_bind) {
            // Maxwell3D::ProcessMacroBind advances the guest-visible
            // cursor even when the bind index is past the 0x80-entry table.
            stage_write(methods.macro_bind_cursor,
                        stage_read(methods.macro_bind_cursor) + Word{1});
        } else if (emitted_method == methods.code_upload) {
            // Maxwell3D::ProcessMacroUpload advances its guest-visible
            // instruction_ptr after EVERY code word, independently of
            // the process-owned native code RAM upload cursor.
            stage_write(methods.code_upload_cursor,
                        stage_read(methods.code_upload_cursor) + Word{1});
        } else if (emitted_method == methods.firmware_call4) {
            // Maxwell3D::ProcessFirmwareCall4 updates scratch[0].
            stage_write(methods.firmware_scratch0, Word{1});
        } else if (emitted_method >= methods.cb_data_start &&
                   emitted_method - methods.cb_data_start < 16) {
            // Every ProcessCBData word advances the CBUF cursor by 4 even
            // when the bounded destination write clips the guest payload.
            stage_write(methods.cb_data_offset,
                        stage_read(methods.cb_data_offset) + Word{4});
        }
    }

    // TU104 code and position RAM are shared by all authenticated GPU
    // channels in ONE process generation (Lichii NativeMacroContext).
    // Execution registers and DRAM are still owned by each GPU channel.
    // Keep Compute uploads in their independent process-shared code bank.
    static constexpr std::size_t MaxCodeWords=0x8000;
    static constexpr std::size_t MaxPositions=0x80;
    // Macro trigger arguments use the 0x1000-word input FIFO limit.
    // TU104 MME_DMA_READ_FIFOED can append a *separate* 0x1000-word
    // transfer to that FIFO (Lichii/Eglantine); it is incorrect to
    // reject such a transfer merely because the trigger has parameters.
    // Bound the aggregate per-invocation FIFO to 256 KiB (16 transfers)
    // so a guest loop cannot accumulate unbounded process memory.
    static constexpr std::size_t MaxFifo=4096;
    static constexpr std::size_t MaxDynamicFifo=16*MaxFifo;
    struct CodeBank {
        mutable std::mutex mutex;
        std::array<Word,MaxCodeWords> code{};
        std::size_t uploaded{};
        // Lichii NativeMacroContext::engine owns one code-upload cursor per
        // process MME bank, not one cursor per GPU channel. All upload
        // producers share both the 96-bit instruction RAM and its cursor.
        std::size_t write_offset{};
        // Unbound position entries reset to PC 0 on TU104. Only allow
        // their implicit default after all three 32-bit words of the
        // first instruction were actually uploaded; a high-bank upload
        // must never execute zero-filled, never-written code at PC 0.
        std::uint8_t initial_instruction_writes{};
        std::array<Word,MaxPositions> positions{};
        std::array<bool,MaxPositions> bound{};
    };
    explicit NativeAmpereMacroState(
        DataRam* shared_dram=nullptr, std::shared_ptr<CodeBank> shared_code={})
        : bank{shared_code ? std::move(shared_code) : std::make_shared<CodeBank>()},
          active_dram{shared_dram ? shared_dram : &owned_dram} {}
    NativeAmpereMacroState(const NativeAmpereMacroState&)=delete;
    NativeAmpereMacroState& operator=(const NativeAmpereMacroState&)=delete;
    [[nodiscard]] bool SetCodePointer(Word instruction_index) {
        std::scoped_lock lock{bank->mutex};
        // TU104 ignores code writes when the guest selects an instruction
        // beyond RAM. Both Lichii and Eglantine clamp that upload cursor
        // to the end of the code bank; treating the pointer as a fatal MME
        // error rejects otherwise valid native GPFIFO command streams.
        // Multiply in 64 bits: the final two RAM words at offsets
        // 0x7ffe/0x7fff are valid upload targets even though they cannot
        // form a complete 96-bit instruction. Match upstream's exact
        // word-level bound without a 32-bit multiplication wrap.
        const std::uint64_t start_word = std::uint64_t{instruction_index} * 3;
        bank->write_offset = start_word < bank->code.size()
                                 ? static_cast<std::size_t>(start_word)
                                 : bank->code.size();
        return true;
    }
    [[nodiscard]] bool PushCode(Word word) {
        std::scoped_lock lock{bank->mutex};
        // A saturated upload cursor is a hardware no-op, not an access
        // beyond RAM and not a failed GPU submission.
        if (bank->write_offset >= bank->code.size()) return true;
        if (bank->write_offset < 3)
            bank->initial_instruction_writes |=
                static_cast<std::uint8_t>(1u << bank->write_offset);
        bank->code[bank->write_offset++]=word;
        bank->uploaded=std::max(bank->uploaded,bank->write_offset);
        return true;
    }
    // Maxwell3D::ProcessMacroUpload increments LOAD_MME_INSTRUCTION_PTR
    // after each 32-bit upload, even if code RAM is saturated. The
    // process-shared TU104 word cursor and this per-channel visible register
    // are distinct; preserve that upstream contract for direct GPFIFO writes.
    [[nodiscard]] bool PushCodeAndAdvanceGuestCursor(Word word, Word& guest_cursor) {
        if (!PushCode(word)) return false;
        ++guest_cursor;
        return true;
    }
    [[nodiscard]] bool SetPositionPointer(Word index) {
        std::scoped_lock lock{bank->mutex};
        // TU104 accepts any position-table upload cursor. Lichii's
        // Maxwell3D::ProcessMacroBind ignores writes beyond its 0x80-entry
        // table but advances the guest-visible u32 cursor regardless.
        // Rejecting the pointer here would abort an otherwise valid GPFIFO.
        position_pointer=index;
        return true;
    }
    [[nodiscard]] bool BindPosition(Word start_pc, bool advance_out_of_range=true) {
        std::scoped_lock lock{bank->mutex};
        // A bind stores the instruction PC without executing it. Out-of-RAM
        // entries may be uploaded as unused/sentinel entries; attempting to
        // EXECUTE one still fails. Native 3D increments the upload register
        // even past the table (Maxwell3D::ProcessMacroBind); native Compute
        // only advances its private pointer for a valid slot (Lichii
        // KeplerCompute::ProcessNativeMethod).
        if (position_pointer < bank->positions.size()) {
            bank->positions[position_pointer]=start_pc;
            bank->bound[position_pointer]=true;
            ++position_pointer;
        } else if (advance_out_of_range) {
            ++position_pointer;
        }
        return true;
    }
    template<class Read, class Emit>
    [[nodiscard]] Result Execute(Word macro_method,
                                 std::span<const Word> parameters,
                                 Read read, Emit emit) {
        return ExecuteWithMutableFifo(
            macro_method, parameters, read,
            [&](Word address, Word value, std::vector<Word>&) {
                return emit(address, value);
            });
    }

    // Stage an entire guest MME invocation before publishing GPU methods.
    // A rejected late register read, invalid emit, or missing terminator
    // must not leave the first half of a draw/PCAS command live. Reads of
    // earlier emitted registers see the pending value, never stale hardware
    // state. The channel DRAM is restored if the interpreter rejects.
    //
    // Some TU104 methods (notably MME_DMA_READ[_FIFOED]) affect the MME's
    // private DRAM/load FIFO while the macro is still executing. The effects
    // overload exposes only those temporary objects to the caller; published
    // GPU register writes remain staged until the full invocation validates.
    template<class Read, class Allowed, class Effect, class Commit, class Valid, class Project>
    [[nodiscard]] Result ExecuteStagedWithEffects(
        Word macro_method, std::span<const Word> parameters,
        Read read, Allowed allowed, Effect effect, Commit commit, Valid valid,
        Project project) {
        // The TU104 interpreter permits up to MaxSteps instructions and each
        // instruction can emit at most two methods. A separate 64K staging cap
        // rejected otherwise valid long MME loops at PC 0x63 on native PS5.
        // Match the existing interpreter ceiling: at most 2M (address,value)
        // pairs, 16 MiB of staged commands, never published before validation.
        // An endless macro remains bounded by MaxSteps and fails atomically.
        static constexpr std::size_t MaxPendingMethods =
            std::size_t{TuringMacroInterpreter::MaxSteps} * 2;
        // Read-only macros should not copy the full 0xc00-word channel RAM.
        // A first DWRITE or DMA RAM mutation snapshots it before any write.
        std::optional<DataRam> old_dram;
        const auto before_dram_write = [&] {
            if (!old_dram) old_dram.emplace(*active_dram);
        };
        const auto restore_dram = [&] {
            if (old_dram) *active_dram = *old_dram;
        };
        std::vector<std::pair<Word, Word>> pending;
        std::unordered_map<Word, Word> shadow;
        const auto stage_read = [&](Word address) -> Word {
            if (const auto it = shadow.find(address); it != shadow.end())
                return it->second;
            return read(address);
        };
        const auto stage_emit = [&](Word address, Word value,
                                    std::vector<Word>& fifo) -> bool {
            if (pending.size() >= MaxPendingMethods || !allowed(address, value))
                return false;
            // Some 3D methods are replayed from shadow RAM rather than
            // storing the raw MME output. Stage the value hardware will
            // expose to subsequent register reads and DMA side effects,
            // while committing the original argument through Maxwell3D.
            const Word applied = project(
                address, value, std::span<const std::pair<Word, Word>>{pending});
            pending.emplace_back(address, value);
            shadow[address] = applied;
            // The real Maxwell method may also update another readable
            // register (e.g. macro bind cursor or CBUF offset). Project
            // only such scalar side effects into the local readback map;
            // aborts discard it without publishing partial GPU commands.
            const auto stage_register_side_effect = [&](Word reg, Word result) {
                shadow[reg] = result;
            };
            // Effects modifying DRAM must snapshot BEFORE their first write.
            return effect(address, applied, fifo, *active_dram, stage_read,
                          before_dram_write, stage_register_side_effect);
        };
        Result result{};
        bool validation_ok{};
        try {
            result = ExecuteWithMutableFifo(
                macro_method, parameters, stage_read, stage_emit,
                before_dram_write);
            // Validation is part of staging. If the channel epoch or a
            // register-read validator throws, restore MME DRAM before the
            // caller rejects the invocation; no methods have been committed.
            if (result.success) validation_ok = valid();
        } catch (...) {
            restore_dram();
            throw;
        }
        if (!result.success || !validation_ok) {
            restore_dram();
            if (result.success)
                return {false, result.pc, result.consumed,
                        "invalid guest MME register read"};
            return result;
        }
        // The external GPU method owner can throw during commit. Restore
        // channel-local DRAM even then; published GPU methods cannot be
        // undone here, so the Puller MUST poison the native channel on
        // that exception rather than resume a partially applied macro.
        try {
            for (const auto& [address, value] : pending)
                commit(address, value);
        } catch (...) {
            restore_dram();
            throw;
        }
        return result;
    }

    template<class Read, class Allowed, class Effect, class Commit, class Valid>
    [[nodiscard]] Result ExecuteStagedWithEffects(
        Word macro_method, std::span<const Word> parameters,
        Read read, Allowed allowed, Effect effect, Commit commit, Valid valid) {
        const auto identity = [](Word, Word value, auto) { return value; };
        return ExecuteStagedWithEffects(
            macro_method, parameters, read, allowed, effect, commit, valid, identity);
    }

    template<class Read, class Allowed, class Commit, class Valid>
    [[nodiscard]] Result ExecuteStaged(
        Word macro_method, std::span<const Word> parameters,
        Read read, Allowed allowed, Commit commit, Valid valid) {
        const auto no_effect = [](Word, Word, std::vector<Word>&,
                                  DataRam&, const auto&, const auto&,
                                  const auto&) { return true; };
        return ExecuteStagedWithEffects(
            macro_method, parameters, read, allowed, no_effect, commit, valid);
    }

    [[nodiscard]] std::size_t UploadedWords() const {
        std::scoped_lock lock{bank->mutex};
        return bank->uploaded;
    }
private:
    template<class Read, class Emit, class BeforeDramWrite = std::nullptr_t>
    [[nodiscard]] Result ExecuteWithMutableFifo(
        Word macro_method, std::span<const Word> parameters,
        Read read, Emit emit, BeforeDramWrite before_dram_write = nullptr) {
        // NVIDIA exposes 256 CALL_MME_MACRO/CALL_MME_DATA method pairs
        // at 0xe00..0xfff, while the hardware position RAM has 128 entries.
        // The high half aliases the same position table, matching Eden's
        // Maxwell path and the observed NX2 C797/C7C0 implementations.
        if(macro_method<0xe00 || macro_method>=0x1000 ||
           (macro_method&1u)!=0u) return {false,0,0,"invalid macro method"};
        // A second channel may upload a macro while this one executes it.
        // Lock code/entry RAM for the entire call, without sharing the
        // interpreter, parameter FIFO or 0xC00-word channel DRAM.
        std::scoped_lock lock{bank->mutex};
        const auto index=
            std::size_t{(macro_method-0xe00u)>>1}%bank->positions.size();
        // The native position table is zero-initialized, not a table of
        // mandatory binds (Lichii Maxwell3D::CallMacroMethod). A fresh
        // entry therefore aliases PC 0 if its instruction exists. Keep
        // rejecting uninitialized and partially uploaded code.
        if (!bank->bound[index] && bank->initial_instruction_writes != 0x7u)
            return {false,0,0,"unbound macro entry"};
        const auto start=bank->positions[index];
        if(std::size_t{start}*3+2>=bank->uploaded)
            return {false,start,0,"instruction outside uploaded RAM"};
        if(parameters.size()>MaxFifo)
            return {false,start,0,"native macro FIFO limit exceeded"};
        // Reuse the per-channel FIFO, as Lichii's native_macro engine does.
        // The former reserve(MaxFifo) allocated 16 KiB on EVERY call,
        // even for a three-word invocation with no DMA_READ_FIFOED.
        auto& fifo = fifo_scratch;
        fifo.clear();
        fifo.reserve(parameters.size());
        fifo.insert(fifo.end(), parameters.begin(), parameters.end());
        interpreter.active_dram=active_dram;
        return interpreter.Execute(
            std::span<const Word>{bank->code.data(),bank->uploaded}, start, fifo, read,
            [&](Word address, Word value) {
                return emit(address, value, fifo);
            }, before_dram_write);
    }
    // The guest-visible position-table pointer is per channel (a Maxwell3D
    // register); code/entry RAM and the MME code-upload cursor are process
    // shared through CodeBank, matching Lichii and Eglantine.
    Word position_pointer{};
    std::shared_ptr<CodeBank> bank;
    TuringMacroInterpreter interpreter;
    DataRam owned_dram{};
    // Never shared across channels. Cleared before each invocation;
    // dynamic FIFOED appends may grow capacity only as needed.
    std::vector<Word> fifo_scratch;
    DataRam* active_dram{};
};
// Process-scoped only: do not share these banks between KProcess lifetimes
// or generations. The registry owns the lifetime; Puller holds a bank
// reference while its GPU channel is current.
struct NativeAmpereMacroBanks {
    std::shared_ptr<NativeAmpereMacroState::CodeBank> graphics{
        std::make_shared<NativeAmpereMacroState::CodeBank>()};
    std::shared_ptr<NativeAmpereMacroState::CodeBank> compute{
        std::make_shared<NativeAmpereMacroState::CodeBank>()};
};
} // namespace Tegra
