#!/usr/bin/env python3
"""Exercise the selected TU104 staging owner beyond the legacy 65,536-method ceiling.

Uses real native_ampere_macro_state.h and real TU104 decoding. This is a
synthetic instruction stream, NOT a replay of DKB/Pokopia's proprietary MME.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

root=Path(__file__).resolve().parents[1]
src=root/"encore-active/eden/src"
state=(src/"video_core/native_ampere_macro_state.h").read_text()
interpreter=(src/"video_core/macro_turing.h").read_text()
assert "ExecuteStagedWithEffects" in state
assert "MaxPendingMethods" in state
assert "PushCodeAndAdvanceGuestCursor(" in state
puller=(src/"video_core/engines/puller.cpp").read_text()
assert "native_3d->PushCodeAndAdvanceGuestCursor(" in puller
assert "MAXWELL3D_REG_INDEX(load_mme.instruction_ptr)]" in puller
assert "MAXWELL3D_REG_INDEX(load_mme.instruction)" in puller
assert "MAXWELL3D_REG_INDEX(shadow_scratch)," in puller
assert "MAXWELL3D_REG_INDEX(shadow_scratch[0])" not in puller
assert "Tegra::NativeMmeCbufWriteOverlay staged_cbuf_writes;" in puller
assert "staged_cbuf_writes.StageIfCbufData(" in puller
assert "staged_cbuf_writes.Apply(source," in puller
assert puller.index("staged_cbuf_writes.StageIfCbufData(") < puller.index(
    "NativeMME::ProjectNative3DRegisterEffects(")
assert puller.index("pusher.memory_manager.ReadBlock(source, data.data(), bytes);") < puller.index(
    "staged_cbuf_writes.Apply(source,")
assert "TuringMacroInterpreter::MaxSteps" in state
assert "for (Word steps = 0; steps < MaxSteps; ++steps)" in interpreter

cpp=r"""
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <vector>
#include "video_core/native_ampere_macro_state.h"

using Word=std::uint32_t;
using State=Tegra::NativeAmpereMacroState;
using Instruction=std::array<Word,3>;

static Instruction Encode(bool end, Word op, Word a, Word imm0, Word imm1,
                          bool emit=false, Word emit_selector=5) {
    std::array<Word,3> bits{};
    auto field=[&](unsigned start,unsigned width,Word value) {
        for(unsigned n=0;n<width;++n)
            if ((value>>n)&1u)
                bits[(start+n)/32] |= Word{1}<<((start+n)%32);
    };
    field(0,1,end ? 1:0);
    field(10,5,op); field(15,5,24);
    field(20,5,a); field(25,5,24); field(30,16,imm0);
    field(46,5,0); field(51,5,24);
    field(56,5,24); field(61,5,24); field(66,16,imm1);
    if(emit) { field(82,3,6); field(85,4,emit_selector); }
    return {bits[2],bits[1],bits[0]};
}
static std::unique_ptr<State> Init(bool invalid_after_loop) {
    auto state=std::make_unique<State>();
    assert(state->SetCodePointer(0));
    // PC0 sets a valid native LOOP over PC1. LOAD0 is a real guest argument.
    // The loop executes PC1 N times; PC2 is reached only after it terminates.
    const std::array<Instruction,4> program{
        Encode(false,23,28,2,0), // LOOP(LOAD0, 2): loop_end = 1
        Encode(false,0,24,0x123,0x251,true),
        Encode(true,0,24,0x789,
               invalid_after_loop ? 0xe00:0x251, invalid_after_loop),
        Encode(false,0,24,0,0)
    };
    for(const auto& instruction:program)
        for(const auto word:instruction)
            assert(state->PushCode(word));
    assert(state->SetPositionPointer(12)); // invoked 0xe18
    assert(state->BindPosition(0));
    return state;
}
// Real decoded TU104 two-ALU register snapshot. Both ALUs read the register
// file before either destination is committed, so ALU1 must see the value
// ALU0 read, not the value ALU0 writes in the SAME instruction.
static Instruction EncodeTwoAlus(bool end, Word imm0, Word imm1,
                                 Word dst0, Word a0, Word b0,
                                 Word dst1, Word a1, Word b1,
                                 bool emit_alu1=false, Word op1=0) {
    std::array<Word,3> bits{};
    const auto put=[&](unsigned start,unsigned width,Word value) {
        for(unsigned n=0;n<width;++n)
            if((value>>n)&1u) bits[(start+n)/32] |= Word{1}<<((start+n)%32);
    };
    put(0,1,end); put(10,5,0); put(15,5,dst0); // ADD in ALU0
    put(20,5,a0); put(25,5,b0); put(30,16,imm0);
    put(46,5,op1); put(51,5,dst1);
    put(56,5,a1); put(61,5,b1); put(66,16,imm1);
    if(emit_alu1) { put(82,3,5); put(85,4,2); } // method=imm0; emit ALU1
    return {bits[2],bits[1],bits[0]};
}
static void VerifyIntraInstructionAluDependency() {
    // PC0: R0 = 5. PC1: ALU0 increments R0 to 6; ALU1 reads the old R0 (5)
    // and adds 1 => 6, emitted before the end delay slot. A sequential
    // per-lane read (Mesa's test simulator) incorrectly emitted 7.
    const std::array<Instruction,3> program{
        EncodeTwoAlus(false,5,0,0,24,25,24,24,24),
        EncodeTwoAlus(true,1,1,0,0,25,1,0,25,true),
        EncodeTwoAlus(false,0,0,24,24,24,24,24,24),
    };
    std::array<Word,9> code{};
    for(std::size_t pc=0;pc<program.size();++pc)
        for(std::size_t part=0;part<3;++part)
            code[pc*3+part]=program[pc][part];
    Tegra::TuringMacroInterpreter interpreter;
    std::vector<Word> fifo;
    const auto read=[](Word) { return Word{0}; };
    Word observed{};
    unsigned emitted{};
    const auto result=interpreter.Execute(
        std::span<const Word>{code},0,fifo,read,
        [&](Word method,Word value) {
            assert(method==1);
            ++emitted;
            observed=value;
            return true;
        });
    assert(result.success && result.pc==2 && result.consumed==0);
    if(observed!=6) std::fprintf(stderr,"NS2_MME_ALU1_SNAPSHOT_FAILED got=%u\\n",observed);
    assert(emitted==1 && observed==6);
    std::puts("NS2_MME_ALU1_SNAPSHOT_PASS pre_read=1 delay_slot=1");

    // Exact NS2 console regression shape: macro 0xe08 PC 0xf, op=31 lane=1,
    // sa=5, sb=8. PC0 sets R5=0x27 and R8=0x1234. PC1 lane 0 overwrites R5
    // with 0xc17 (an out-of-range DRAM index), while lane 1 DWRITE stores R8
    // at the pre-read R5 (0x27). A per-lane read fails with data RAM write out
    // of bounds instead of writing DRAM[0x27]=0x1234.
    const std::array<Instruction,3> dwrite_program{
        EncodeTwoAlus(false,0x27,0x1234,5,24,25,8,24,25),
        EncodeTwoAlus(true,0xc17,0,5,24,25,24,5,8,false,31),
        EncodeTwoAlus(false,0,0,24,24,24,24,24,24),
    };
    std::array<Word,9> dwrite_code{};
    for(std::size_t pc=0;pc<dwrite_program.size();++pc)
        for(std::size_t part=0;part<3;++part)
            dwrite_code[pc*3+part]=dwrite_program[pc][part];
    Tegra::TuringMacroInterpreter dwrite_interp;
    std::vector<Word> no_fifo;
    unsigned no_emit{};
    const auto dwrite_result=dwrite_interp.Execute(
        std::span<const Word>{dwrite_code},0,no_fifo,read,
        [&](Word,Word) { ++no_emit; return true; });
    assert(dwrite_result.success && dwrite_result.pc==2 && no_emit==0);
    assert(dwrite_interp.dram[0x27]==0x1234);
    assert(dwrite_interp.dram[0x28]==0);
    assert(dwrite_interp.data_ram_writes.size()==1 &&
           dwrite_interp.data_ram_writes[0].first==0x27);
    std::puts("NS2_MME_DWRITE_PRE_READ_PASS index=0x27 lane1=1");
}

static void VerifyInstructionBudget() {
    // The production TU104 interpreter must distinguish a huge finite LOOP
    // from a branch that never advances. Both fail safely at the same cap.
    const std::array<Instruction, 3> program{
        Encode(false, 23, 28, 2, 0),  // LOOP(LOAD0, two-instruction body)
        Encode(false, 0, 24, 0, 0),   // No methods emitted
        Encode(true, 0, 24, 0, 0)
    };
    std::array<Word, 9> code{};
    for (std::size_t i = 0; i < program.size(); ++i)
        for (std::size_t w = 0; w < 3; ++w)
            code[i * 3 + w] = program[i][w];
    const auto read = [](Word) { return Word{0}; };
    const auto emit = [](Word, Word) { return true; };
    Tegra::TuringMacroInterpreter interpreter;
    std::vector<Word> huge{Word{2'000'000}};
    const auto exceeded = interpreter.Execute(
        std::span<const Word>{code}, 0, huge, read, emit);
    assert(!exceeded.success && exceeded.error == "instruction limit exceeded");
    assert(exceeded.pc == 1 && exceeded.consumed == 1);
    assert(exceeded.loop_remaining == 1'000'000);
    assert(exceeded.loop_first == 0 && exceeded.loop_last == 1);
    assert(exceeded.pc_ops[0] == 0 && exceeded.pc_immediates[0] == 0);

    const Instruction self_branch = Encode(false, 24, 24, 0, 0);
    std::vector<Word> empty;
    const auto stalled = interpreter.Execute(
        std::span<const Word>{self_branch}, 0, empty, read, emit);
    assert(!stalled.success && stalled.error == "instruction limit exceeded");
    assert(stalled.pc == 0 && stalled.consumed == 0);
    assert(stalled.loop_remaining == 0 && stalled.pc_ops[0] == 24);
    assert(stalled.pc_immediates[0] == 0);
    std::puts("NS2_MME_LIMIT_FRONTIER_PASS finite_oversize=1 branch_loop=1");
}

static void VerifyStagedCbufOverlay() {
    // Execute the actual production overlay on a byte-for-byte guest memory
    // image. The first CBUF word crosses a DMA_READ word boundary on purpose.
    Tegra::NativeMmeCbufWriteOverlay overlay;
    std::array<Word,0x200> regs{};
    regs[0x170]=16; regs[0x171]=0; regs[0x172]=0x1000; regs[0x173]=2;
    const auto read=[&](Word reg) {return regs.at(reg);};
    overlay.StageIfCbufData(0x180,0xa1b2c3d4U,
                            0x180,0x170,0x171,0x172,0x173,read);
    regs[0x173]=6;
    overlay.StageIfCbufData(0x18f,0x55667788U,
                            0x180,0x170,0x171,0x172,0x173,read);
    // Two writes: 1002..1005 = d4 c3 b2 a1, 1006..1009 = 88 77 66 55.
    std::array<Word,2> data{0x11111111,0x22222222};
    overlay.Apply(0x1002,std::span<Word>{data});
    assert(data[0]==0xa1b2c3d4U && data[1]==0x55667788U);
    // Later writes to the same CBUF byte range win.
    regs[0x173]=2;
    overlay.StageIfCbufData(0x180,0x12345678U,
                            0x180,0x170,0x171,0x172,0x173,read);
    data={0,0};
    overlay.Apply(0x1002,std::span<Word>{data});
    assert(data[0]==0x12345678U && data[1]==0x55667788U);
    // Maxwell's clipped CBUF tail must not create phantom bytes.
    regs[0x173]=15;
    overlay.StageIfCbufData(0x180,0xffffffffU,
                            0x180,0x170,0x171,0x172,0x173,read);
    data={0,0};
    overlay.Apply(0x100e,std::span<Word>{data});
    assert(data[0]==0 && data[1]==0);
    // An overflowing 64-bit address must not alias a valid low GPU VA.
    regs[0x171]=0xffffffffU;regs[0x172]=0xfffffffeU;regs[0x173]=0;
    overlay.StageIfCbufData(0x180,0xffffffffU,
                            0x180,0x170,0x171,0x172,0x173,read);
    data={0,0};
    overlay.Apply(0,std::span<Word>{data});
    assert(data[0]==0 && data[1]==0);
    std::puts("NS2_STAGED_CBUF_OVERLAY_PASS unaligned=1 last_write=1 clipped=1 overflow=1");
}

static void VerifyStagedCbufDmaRollback() {
    using Overlay=Tegra::NativeMmeCbufWriteOverlay;
    constexpr State::Native3DReadbackMethods methods{
        0x120,0x121,0x118,0x119,0x122,0x123,0x180,0x173};
    const std::array<Instruction,3> program{{
        Encode(false,0,24,0x4455,0x180,true), // CBUF data
        Encode(true,0,24,1,0x157,true),      // DMA_READ 1 word
        Encode(false,0,24,7,0x200,true),    // delayed final GPU method
    }};
    for (bool reject_late : {false,true}) {
        State::DataRam dram{};
        dram[0]=0xcafefeedU;
        State macro{&dram};
        assert(macro.SetCodePointer(0));
        for (const auto& instruction : program)
            for (const Word part : instruction)
                assert(macro.PushCode(part));
        assert(macro.SetPositionPointer(12));
        assert(macro.BindPosition(0));
        std::array<Word,0x200> regs{};
        regs[0x170]=16; regs[0x171]=0; regs[0x172]=0x1000;regs[0x173]=0;
        regs[0x154]=0; regs[0x155]=0x1000; regs[0x156]=0;
        Word guest_word=0xdeadbeefU;
        unsigned commits=0;
        bool observed_uncommitted=false;
        Overlay overlay;
        const auto read=[&](Word reg) {return regs.at(reg);};
        const auto effect=[&](Word method,Word value,std::vector<Word>&,
                              State::DataRam& ram,const auto& staged_read,
                              const auto& before_write,const auto& stage_write) {
            overlay.StageIfCbufData(method,value,0x180,0x170,0x171,0x172,
                                    0x173,staged_read);
            State::ProjectNative3DRegisterEffects(
                methods,method,staged_read,stage_write);
            if(method==0x157) {
                assert(guest_word==0xdeadbeefU);
                std::array<Word,1> dma_data{guest_word};
                overlay.Apply(0x1000,std::span<Word>{dma_data});
                before_write();
                ram[0]=dma_data[0];
                observed_uncommitted=(dma_data[0]==0x4455U);
            }
            return true;
        };
        const auto allowed=[&](Word method,Word) {
            return method<0xe00 && (!reject_late || method!=0x200);
        };
        const auto commit=[&](Word method,Word value) {
            ++commits;
            if(method==0x180) guest_word=value;
        };
        const auto result=macro.ExecuteStagedWithEffects(
            0xe18,std::span<const Word>{},read,allowed,effect,commit,
            [] {return true;});
        assert(observed_uncommitted);
        if(reject_late) {
            assert(!result.success && commits==0);
            assert(guest_word==0xdeadbeefU && dram[0]==0xcafefeedU);
        } else {
            assert(result.success && commits==3);
            assert(guest_word==0x4455U && dram[0]==0x4455U);
        }
    }
    std::puts("NS2_STAGED_CBUF_DMA_ROLLBACK_PASS raw=1 commit=1 abort=1");
}
static void VerifyStagedRegisterEffects() {
    // All three indirect GPU register mutations are part of the selected
    // C797 method owner. A macro can read them BEFORE its methods commit.
    constexpr State::Native3DReadbackMethods methods{
        0x120, 0x121, 0x118, 0x119, 0x122, 0x123, 0x180, 0x175};
    constexpr Word observed_method = 0x1ff;
    struct Probe { Word method, register_to_read, prior, expected; };
    const std::array<Probe, 5> probes{{
        {methods.macro_bind, methods.macro_bind_cursor, 7, 8},
        {methods.code_upload, methods.code_upload_cursor, 13, 14},
        {methods.firmware_call4, methods.firmware_scratch0, 0, 1},
        {methods.cb_data_start, methods.cb_data_offset, 20, 24},
        {methods.cb_data_start+15, methods.cb_data_offset, 40, 44},
    }};
    for (const auto probe : probes) {
        auto state=std::make_unique<State>();
        assert(state->SetCodePointer(0));
        const std::array<Instruction, 3> program{
            Encode(false, 0, 24, 0x55, probe.method, true),
            // MME_READ(probe.register_to_read) -> EMIT result, not an
            // already committed GPU register or an invented cached value.
            Encode(true, 22, 25, probe.register_to_read, observed_method, true, 1),
            Encode(false, 0, 24, 0, 0),
        };
        for (const auto& instruction : program)
            for (const auto word : instruction)
                assert(state->PushCode(word));
        assert(state->SetPositionPointer(12));
        assert(state->BindPosition(0));

        std::array<Word, 0x200> regs{};
        regs[probe.register_to_read]=probe.prior;
        const auto read=[&](Word reg) {
            assert(reg < regs.size());
            return regs[reg];
        };
        const auto effect=[&](Word method, Word, std::vector<Word>&,
                              State::DataRam&, const auto& staged_read,
                              const auto&, const auto& stage_write) {
            State::ProjectNative3DRegisterEffects(
                methods, method, staged_read, stage_write);
            return true;
        };
        const auto valid=[] { return true; };
        std::size_t commits{};
        Word observed{};
        const auto commit=[&](Word method, Word value) {
            ++commits;
            if (method == observed_method) observed=value;
        };
        std::vector<Word> no_parameters;
        const auto allowed=[](Word method, Word) { return method < 0xe00; };
        const auto outcome=state->ExecuteStagedWithEffects(
            0xe18, std::span<const Word>{no_parameters},
            read, allowed, effect, commit, valid);
        assert(outcome.success && outcome.consumed==0 && commits==2);
        assert(observed==probe.expected);
        // Reject after the first staged output: neither the parent method
        // nor its projected indirect register may become a real commit.
        commits=0;
        const auto deny_observed=[&](Word method,Word) {
            return method != observed_method;
        };
        const auto rejected=state->ExecuteStagedWithEffects(
            0xe18, std::span<const Word>{no_parameters},
            read, deny_observed, effect, commit, valid);
        assert(!rejected.success &&
               rejected.error=="unsupported emitted method");
        assert(commits==0 && regs[probe.register_to_read]==probe.prior);
    }
    std::puts("NS2_STAGED_REGISTER_EFFECTS_PASS bind=1 code=1 firmware=1 cbdata=2 abort=1");
}
static void VerifyCodeUploadCursor() {
    State state;
    Word guest_cursor=2;
    assert(state.SetCodePointer(guest_cursor));
    assert(state.PushCodeAndAdvanceGuestCursor(0x123, guest_cursor));
    assert(guest_cursor==3 && state.UploadedWords()==7);
    assert(state.PushCodeAndAdvanceGuestCursor(0x234, guest_cursor));
    assert(guest_cursor==4 && state.UploadedWords()==8);
    // TU104 ignores a saturated code bank but still increments the
    // Maxwell visible register, even across the u32 guest wrap.
    assert(state.SetCodePointer(0xffffffffU));
    guest_cursor=0xffffffffU;
    assert(state.PushCodeAndAdvanceGuestCursor(0x345, guest_cursor));
    assert(guest_cursor==0 && state.UploadedWords()==8);
    std::puts("NS2_MME_CODE_UPLOAD_CURSOR_PASS live=1 saturated=1 wrap=1");
}

int main() {
    VerifyIntraInstructionAluDependency();
    VerifyInstructionBudget();
    VerifyCodeUploadCursor();
    VerifyStagedRegisterEffects();
    VerifyStagedCbufOverlay();
    VerifyStagedCbufDmaRollback();
    // The valid stream exceeds the old staging ceiling but remains well
    // below the interpreter's existing one-million-step loop limit.
    constexpr Word iterations=65540;
    const std::array<Word,1> args{iterations};
    const auto read=[](Word) { return Word{0}; };
    const auto allowed=[](Word address,Word) { return address < 0xe00; };
    const auto valid=[] { return true; };
    std::size_t commits=0;
    auto state=Init(false);
    const auto ok=state->ExecuteStaged(
        0xe18,std::span<const Word>{args},read,allowed,
        [&](Word method,Word value) {
            assert(method==0x251 && value==0x123);
            ++commits;
        },valid);
    assert(ok.success && ok.consumed==1 && commits==iterations);
    assert(state->UploadedWords()==12);

    // Rejection AFTER 65,540 earlier valid writes must still publish ZERO.
    commits=0;
    auto invalid=Init(true);
    const auto rejected=invalid->ExecuteStaged(
        0xe18,std::span<const Word>{args},read,allowed,
        [&](Word,Word) { ++commits; },valid);
    assert(!rejected.success && rejected.error=="unsupported emitted method");
    assert(rejected.consumed==1 && commits==0);
    // A real DMA/DRAM rollback test remains in the selected P0 graphics test;
    // this specific witness covers the atomic method publication frontier.
    std::puts("NS2_STAGED_LONG_MACRO_PASS emitted=65541 atomic_reject=1");
}
"""
with tempfile.TemporaryDirectory(prefix="ns2-mme-budget-") as tmp:
    source=Path(tmp)/"host.cpp"
    source.write_text(cpp)
    for cc in ("g++","clang++"):
        if not shutil.which(cc):
            raise RuntimeError(f"required compiler unavailable: {cc}")
        binary=Path(tmp)/(cc+"-host")
        command=[cc,"-std=c++20","-O1","-g0","-pthread",
                 "-fsanitize=undefined","-fno-sanitize-recover=all",
                 "-I",str(src),str(source),"-o",str(binary)]
        subprocess.run(command,check=True,timeout=90)
        result=subprocess.run([str(binary)],capture_output=True,text=True,timeout=60)
        if result.returncode:
            raise RuntimeError(f"{cc} failed ({result.returncode}):\n{result.stderr[-3000:]}")
        if "NS2_MME_ALU1_SNAPSHOT_PASS" not in result.stdout:
            raise RuntimeError(f"{cc}: real pre-read ALU snapshot witness missing")
        if "NS2_MME_DWRITE_PRE_READ_PASS" not in result.stdout:
            raise RuntimeError(f"{cc}: real DWRITE pre-read address witness missing")
        if "NS2_MME_CODE_UPLOAD_CURSOR_PASS" not in result.stdout:
            raise RuntimeError(f"{cc}: real code-upload cursor witness missing")
        if "NS2_STAGED_CBUF_OVERLAY_PASS" not in result.stdout or            "NS2_STAGED_CBUF_DMA_ROLLBACK_PASS" not in result.stdout:
            raise RuntimeError(f"{cc}: real staged CBUF DMA rollback witness missing")
        if "NS2_STAGED_REGISTER_EFFECTS_PASS" not in result.stdout:
            raise RuntimeError(f"{cc}: real staged side-effects witness missing")
        if "NS2_STAGED_LONG_MACRO_PASS" not in result.stdout:
            raise RuntimeError(f"{cc}: positive witness missing")
        print(cc,result.stdout.strip())
    # Exact negative mutant: the legacy 64K limit must reject the same
    # guest instruction stream before publishing any method. This confirms
    # the long-stream positive is testing the selected production budget.
    legacy="std::size_t{TuringMacroInterpreter::MaxSteps} * 2;"
    assert state.count(legacy)==1
    mutant=root/"encore-active/eden/src/video_core/native_ampere_macro_state.h"
    legacy_dir=Path(tmp)/"legacy/video_core"
    legacy_dir.mkdir(parents=True)
    (legacy_dir/"native_ampere_macro_state.h").write_text(
        state.replace(legacy,"65536;"))
    # The included macro_turing.h is still the exact current production file.
    old_binary=Path(tmp)/"legacy-host"
    subprocess.run(["g++","-std=c++20","-O1","-g0","-pthread",
                    "-I",str(Path(tmp)/"legacy"),"-I",str(src),
                    str(source),"-o",str(old_binary)],check=True,timeout=90)
    old_run=subprocess.run([str(old_binary)],capture_output=True,text=True,timeout=60)
    if old_run.returncode==0 or "ok.success" not in old_run.stderr:
        raise RuntimeError("legacy 64K method-limit negative mutant not detected")
    print("NS2_MME_LEGACY_64K_MUTANT_DETECTED")
    # A sequential per-lane read (Mesa's test simulator) must fail the
    # pre-read ALU snapshot witness and the DWRITE address regression.
    current_alu = "            std::array<Word, 2> xs{}, ys{};\n            for (Word lane = 0; lane < 2; ++lane) {\n                if (mask & (1U << lane)) {\n                    xs[lane] = get(d.src_a[lane], lane);\n                    ys[lane] = get(d.src_b[lane], lane);\n                }\n            }\n            Word next_pc = pc + 1;\n            bool branch_cancels_end{};\n            for (Word lane = 0; lane < 2 && error.empty(); ++lane) {\n                if (!(mask & (1U << lane))) continue;\n                const Word x = xs[lane], y = ys[lane];"
    sequential_alu = "            Word next_pc = pc + 1;\n            bool branch_cancels_end{};\n            for (Word lane = 0; lane < 2 && error.empty(); ++lane) {\n                if (!(mask & (1U << lane))) continue;\n                const Word x = get(d.src_a[lane], lane);\n                const Word y = get(d.src_b[lane], lane);"
    assert interpreter.count(current_alu) == 1
    legacy_alu = Path(tmp)/"legacy_alu/video_core"
    legacy_alu.mkdir(parents=True)
    (legacy_alu/"macro_turing.h").write_text(interpreter.replace(current_alu, sequential_alu))
    wrong_binary=Path(tmp)/"old-alu-host"
    subprocess.run(["g++","-std=c++20","-O0","-g0","-pthread",
                    "-I",str(legacy_alu.parent),"-I",str(src),
                    str(source),"-o",str(wrong_binary)],check=True,timeout=90)
    wrong_run=subprocess.run([str(wrong_binary)],capture_output=True,text=True,timeout=45)
    if wrong_run.returncode == 0 or "NS2_MME_ALU1_SNAPSHOT_FAILED got=7" not in wrong_run.stderr:
        raise RuntimeError("per-lane sequential ALU mutant not detected: "+wrong_run.stderr[-1000:])
    print("NS2_MME_ALU1_SEQUENTIAL_READ_MUTANT_DETECTED")

print("NS2_MME_BUDGET_SELECTED_CPP_PASS gcc=1 clang=1 abort_late=1 mutant=1")


# Regression for real process-scoped TU104 code ownership. The source-extracted
# AcquireNativeMacroBanks implementation and the actual registry headers must
# preserve a process's uploaded program across its last channel unbind/rebind.
# Only the final GPU-session unregister may retire the banks. This does not
# claim to replay a proprietary DKB/Pokopia macro or validate PS5 gameplay.
registry_header = (src/"core/hle/service/nvdrv/devices/native_gpu_channel_registry.h").read_text()
shared_owner = (src/"core/hle/service/am/service/gpu_worker_shared.cpp").read_text()
puller_owner = (src/"video_core/engines/puller.cpp").read_text()
assert "void RetireProcessGeneration(" in registry_header
assert "NativeGpuProcessRegistry::Instance().IsCurrent({process, generation})" in registry_header
assert "RetireProcessGeneration(ticket->process, ticket->generation)" in shared_owner
method_start = ("std::shared_ptr<Tegra::NativeAmpereMacroBanks>\n"
                "NativeGpuChannelRegistry::AcquireNativeMacroBanks(")
assert puller_owner.count(method_start) == 1
method_body = method_start + puller_owner.split(method_start, 1)[1].split("\n}\n", 1)[0] + "\n}\n"
ownership_cpp = r"""
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <cstdio>
#include "core/hle/service/nvdrv/devices/native_gpu_channel_registry.h"
#include "video_core/native_ampere_macro_state.h"
namespace Service::Nvidia::Devices {
""" + method_body + r"""
} // namespace Service::Nvidia::Devices
int main() {
    alignas(std::max_align_t) std::array<unsigned char,64> process_mem{};
    alignas(std::max_align_t) std::array<unsigned char,64> channel_mem_a{};
    alignas(std::max_align_t) std::array<unsigned char,64> channel_mem_b{};
    auto* process=reinterpret_cast<Kernel::KProcess*>(process_mem.data());
    auto* a=reinterpret_cast<Tegra::Control::ChannelState*>(channel_mem_a.data());
    auto* b=reinterpret_cast<Tegra::Control::ChannelState*>(channel_mem_b.data());
    auto& processes=Service::Nvidia::Devices::NativeGpuProcessRegistry::Instance();
    auto& channels=Service::Nvidia::Devices::NativeGpuChannelRegistry::Instance();
    assert(processes.Register(process));
    assert(processes.Register(process)); // independent live GPU-session ref
    const auto ticket=processes.CaptureTicket(process);
    assert(ticket);
    assert(channels.Bind(a,process));
    auto first=channels.AcquireNativeMacroBanks(a);
    assert(first);
    auto original_bank=first->graphics;
    Tegra::NativeAmpereMacroState macro{nullptr,original_bank};
    assert(macro.SetCodePointer(0));
    assert(macro.PushCode(0x12345678));
    assert(macro.UploadedWords()==1);
    std::weak_ptr<Tegra::NativeAmpereMacroBanks> lifetime=first;
    channels.Unbind(a); // last channel, but process generation is still live
    assert(channels.Bind(b,process));
    auto second=channels.AcquireNativeMacroBanks(b);
    assert(second==first);
    Tegra::NativeAmpereMacroState rebound{nullptr,second->graphics};
    assert(rebound.UploadedWords()==1);
    channels.Unbind(b);
    first.reset();
    second.reset();
    assert(!lifetime.expired()); // registry still owns live process banks
    processes.Unregister(process); // one of two GPU sessions closes
    channels.RetireProcessGeneration(ticket->process,ticket->generation);
    assert(!lifetime.expired()); // remaining GPU session still owns epoch
    processes.Unregister(process); // last GPU session closes
    channels.RetireProcessGeneration(ticket->process,ticket->generation);
    assert(lifetime.expired()); // registry released process-scoped banks
    // A recycled process address gets a fresh generation, never old MME RAM.
    assert(processes.Register(process));
    const auto fresh_ticket=processes.CaptureTicket(process);
    assert(fresh_ticket && fresh_ticket->generation!=ticket->generation);
    assert(channels.Bind(a,process));
    auto fresh=channels.AcquireNativeMacroBanks(a);
    assert(fresh && fresh->graphics!=original_bank);
    Tegra::NativeAmpereMacroState new_macro{nullptr,fresh->graphics};
    assert(new_macro.UploadedWords()==0);
    channels.Unbind(a);
    fresh.reset();
    processes.Unregister(process);
    channels.RetireProcessGeneration(process,fresh_ticket->generation);
    std::puts("NS2_MME_PROCESS_EPOCH_LIFETIME_PASS rebind=1 prior_code=1 final_release=1 generation=1");
}
"""
with tempfile.TemporaryDirectory(prefix="ns2-mme-epoch-") as tmp:
    source=Path(tmp)/"epoch.cpp"
    source.write_text(ownership_cpp)
    for cc in ("g++","clang++"):
        binary=Path(tmp)/(cc+"-epoch")
        subprocess.run(
            [cc,"-std=c++20","-O1","-g0","-pthread","-fsanitize=undefined",
             "-fno-sanitize-recover=all","-I",str(src),str(source),"-o",str(binary)],
            check=True,timeout=90)
        result=subprocess.run([str(binary)],capture_output=True,text=True,timeout=60)
        if result.returncode or "NS2_MME_PROCESS_EPOCH_LIFETIME_PASS" not in result.stdout:
            raise RuntimeError(f"{cc}: real process epoch lifetime regression failed:"
                               f"\n{result.stderr[-3000:]}\n{result.stdout[-3000:]}")
        print(cc,result.stdout.strip())


# Regression on the PS5-SELECTED native Vulkan query dirty decision used
# by MME_DMA_READ; headless/vulkan.cmake replaces vk_rasterizer.cpp with
# vulkan_rasterizer.cpp. Compile the selected C++ method, not just its pinned
# non-native mirror. Also check the GL and QueryCacheBase contracts.
# Reports can be dirty even at low GPU accuracy, independently of buffers.
vk_source=(src/"video_core/renderer_vulkan/vulkan_rasterizer.cpp").read_text()
gl_source=(src/"video_core/renderer_opengl/gl_rasterizer.cpp").read_text()
query_source=(src/"video_core/query_cache/query_cache_base.h").read_text()
def extract_must_flush(source, owner):
    marker="bool Rasterizer"+owner+"::MustFlushRegion("
    assert source.count(marker)==1
    return marker + source.split(marker,1)[1].split("\n}",1)[0] + "\n}"
assert query_source.count("[[nodiscard]] bool IsRegionGpuModified(VAddr addr, size_t size) {")==1
query_method="    [[nodiscard]] bool IsRegionGpuModified(VAddr addr, size_t size) {" + query_source.split(
    "[[nodiscard]] bool IsRegionGpuModified(VAddr addr, size_t size) {",1
)[1].split("\n    }",1)[0] + "\n    }"
query_witness=r"""
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <utility>
#include <vector>
using u64=std::uint64_t;
using DAddr=std::uint64_t;
using VAddr=std::uint64_t;
namespace VideoCommon {
enum class CacheType:unsigned {None=0,BufferCache=1,TextureCache=2,QueryCache=4,All=7};
constexpr CacheType operator&(CacheType a,CacheType b) {
    return static_cast<CacheType>(static_cast<unsigned>(a)&static_cast<unsigned>(b));
}
}
constexpr bool True(VideoCommon::CacheType v){return static_cast<unsigned>(v)!=0;}
namespace Settings {
bool high=false;
bool IsGPULevelHigh(){return high;}
}
// These are the native Vulkan page ownership guards. Keep them permissive
// here so the query-only test exercises QueryCache, never texture/buffer.
namespace Eden {
struct BufferPages {static bool NeverRegistered(DAddr,u64){return false;}};
struct ImagePages {static bool NeverHeld(DAddr,u64){return false;}};
}
class QueryCache {
public:
    using QueryLocation=std::size_t;
    struct Report {DAddr address;u64 size;bool dirty;};
    std::vector<Report> reports{};
    unsigned probes{};
    template<bool,typename F>
    void IterateCache(VAddr address,std::size_t size,F&& f) {
        ++probes;
        for(std::size_t i=0;i<reports.size();++i) {
            const auto& r=reports[i];
            if(address<r.address+r.size && r.address<address+size)
                if(f(i))break;
        }
    }
    bool IsQueryDirty(QueryLocation at) const {return reports.at(at).dirty;}
""" + query_method + r"""
};
struct FakeCache {
    std::mutex mutex{};
    bool dirty{};
    unsigned probes{};
    bool IsRegionGpuModified(DAddr,u64){++probes;return dirty;}
};
class RasterizerVulkan {
public:
    FakeCache texture_cache,buffer_cache;
    QueryCache query_cache;
    bool MustFlushRegion(DAddr,u64,VideoCommon::CacheType);
};
class RasterizerOpenGL {
public:
    FakeCache texture_cache,buffer_cache;
    QueryCache query_cache;
    bool MustFlushRegion(DAddr,u64,VideoCommon::CacheType);
};
""" + extract_must_flush(vk_source,"Vulkan") + "\n" + extract_must_flush(gl_source,"OpenGL") + r"""
template<class R> void Check() {
    using C=VideoCommon::CacheType;
    R r;
    r.query_cache.reports.push_back({0x2000,16,true});
    Settings::high=false;
    assert(r.MustFlushRegion(0x2008,4,C::QueryCache));
    assert(r.MustFlushRegion(0x2008,4,C::All));
    assert(!r.MustFlushRegion(0x3000,4,C::QueryCache));
    assert(!r.MustFlushRegion(0x2008,4,C::BufferCache));
    assert(!r.MustFlushRegion(0x2008,4,C::TextureCache));
    r.buffer_cache.dirty=true;
    assert(r.MustFlushRegion(0x2008,4,C::BufferCache));
    r.buffer_cache.dirty=false;
    r.texture_cache.dirty=true;
    assert(!r.MustFlushRegion(0x2008,4,C::TextureCache));
    Settings::high=true;
    assert(r.MustFlushRegion(0x2008,4,C::TextureCache));
    assert(r.MustFlushRegion(0x2008,4,C::QueryCache));
    r.query_cache.reports[0].dirty=false;
    assert(!r.MustFlushRegion(0x2008,4,C::QueryCache));
    // Query and buffer cache owners are independent and unchanged.
    assert(r.query_cache.probes>=3);
}
int main() {
    Check<RasterizerVulkan>();
    Check<RasterizerOpenGL>();
    std::puts("NS2_QUERY_DIRTY_GPU_SNAPSHOT_CPP_PASS ps5_native_vk=1 gl=1 query_only=1 low_accuracy=1");
}
"""
with tempfile.TemporaryDirectory(prefix="ns2-query-native-coherence-") as tmp:
    source=Path(tmp)/"query.cpp"
    source.write_text(query_witness)
    for cc in ("g++","clang++"):
        binary=Path(tmp)/(cc+"-query")
        subprocess.run(
            [cc,"-std=c++20","-O1","-g0","-pthread","-Wall","-Wextra","-Werror",
             "-fsanitize=undefined","-fno-sanitize-recover=all",
             str(source),"-o",str(binary)],check=True,timeout=60)
        result=subprocess.run([str(binary)],capture_output=True,text=True,timeout=30)
        if result.returncode or "NS2_QUERY_DIRTY_GPU_SNAPSHOT_CPP_PASS" not in result.stdout:
            raise RuntimeError(f"{cc}: real rasterizer/query cache source failed:"
                               f"\n{result.stderr[-3000:]}\n{result.stdout[-3000:]}")
        print(cc,result.stdout.strip())
    # Negative mutant of the pre-fix rasterizer must NOT pass the same
    # query-only low-accuracy test. A string check alone cannot certify it.
    old_block = """    if (True(which & VideoCommon::CacheType::QueryCache) &&
        query_cache.IsRegionGpuModified(addr, size)) {
        return true;
    }
"""
    assert query_witness.count(old_block)==2
    mutant=Path(tmp)/"query-old.cpp"
    mutant.write_text(query_witness.replace(old_block,""))
    binary=Path(tmp)/"old-query"
    subprocess.run(["g++","-std=c++20","-O0","-g0","-pthread",
                    str(mutant),"-o",str(binary)],check=True,timeout=60)
    old_run=subprocess.run([str(binary)],capture_output=True,text=True,timeout=30)
    if old_run.returncode==0 or "Check()" not in old_run.stderr:
        raise RuntimeError("Legacy query-dirty missing mutant was not rejected")
    print("NS2_QUERY_DIRTY_MISSING_OWNER_MUTANT_DETECTED")


# Verify the actual active Puller C++ query-dependent DMA admission and
# fence ordering. Query reports cannot be read before their host results
# retire; plain buffer spans must not acquire a forced GPU wait.
# This source-extracted test covers the owner, not a game-specific macro.
puller_source=(src/"video_core/engines/puller.cpp").read_text()
assert '#include "video_core/renderer_base.h"' in puller_source
start_marker="                constexpr GPUVAddr QueryReportOverlap = 15;\n"
end_marker="                pusher.memory_manager.ReadBlock(source, data.data(), bytes);"
assert puller_source.count(start_marker)==1
dma_read_owner=start_marker+puller_source.split(start_marker,1)[1].split(end_marker,1)[0]+end_marker
assert dma_read_owner.count("ReleaseFences(true)") == 1
assert "query_probe_start, query_probe_bytes" in dma_read_owner
assert dma_read_owner.index("FlushRegion(")<dma_read_owner.index("ReleaseFences(true)")<dma_read_owner.index("ReadBlock(")
cpp=r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>
using u32=std::uint32_t;
using GPUVAddr=std::uint64_t;
namespace VideoCommon { enum class CacheType{QueryCache}; }
namespace Tegra { struct NativeAmpereMacroState {static constexpr size_t MaxFifo=4096;}; }
static std::vector<int> calls;
static bool pending=false;
static bool retired=false;
static GPUVAddr report_start=0x1000;
struct FakeMemory {
    bool IsMemoryDirty(GPUVAddr begin,size_t size,VideoCommon::CacheType kind) {
        assert(kind==VideoCommon::CacheType::QueryCache);
        calls.push_back(1);
        // QueryCache stores the first word; a timestamp lives at +8.
        return pending && begin<=report_start && report_start<begin+size;
    }
    void FlushRegion(GPUVAddr begin,size_t size,VideoCommon::CacheType kind) {
        assert(kind==VideoCommon::CacheType::QueryCache);
        assert(begin<=report_start && report_start<begin+size);
        calls.push_back(2);
    }
    void ReadBlock(GPUVAddr,void* out,size_t bytes) {
        calls.push_back(4);
        assert(!pending || retired);
        assert(bytes<=Tegra::NativeAmpereMacroState::MaxFifo*4);
        if(bytes) static_cast<u32*>(out)[0]=retired ? 0x1234u : 7u;
    }
};
struct FakeRasterizer {
    void ReleaseFences(bool forced) {
        assert(forced);
        calls.push_back(3); retired=true;
    }
};
struct FakeRenderer { FakeRasterizer rasterizer;
    FakeRasterizer* ReadRasterizer(){return &rasterizer;}
};
struct FakeGpu { FakeRenderer renderer;
    FakeRenderer& Renderer(){return renderer;}
};
struct FakeSystem { FakeGpu gpu;
    FakeGpu& GPU(){return gpu;}
};
struct FakePusher { FakeMemory memory_manager; FakeSystem system; };
static void run_dma(FakePusher& pusher,GPUVAddr source,std::size_t bytes) {
""" + dma_read_owner + r"""
    assert(bytes==0 || data[0]==(retired?0x1234u:7u));
}
int main() {
    FakePusher pusher;
    calls.clear(); pending=false; retired=false; report_start=0x1000;
    run_dma(pusher,0x1008,4);
    assert((calls==std::vector<int>{1,4}));
    // The guest reads only the timestamp at +8, not the query's base.
    calls.clear(); pending=true; retired=false; report_start=0x1000;
    run_dma(pusher,0x1008,4);
    assert((calls==std::vector<int>{1,2,3,4}));
    calls.clear(); pending=true; retired=false; report_start=0x1000;
    run_dma(pusher,0x1000,4);
    assert((calls==std::vector<int>{1,2,3,4}));
    // Do not underflow the GPU address when the report starts at zero.
    calls.clear(); pending=true; retired=false; report_start=0;
    run_dma(pusher,8,4);
    assert((calls==std::vector<int>{1,2,3,4}));
    std::puts("NS2_NATIVE_MME_QUERY_DMA_HOST_PASS dirty=waited clean=no_wait timestamp_overlap=1 address_zero=1 ordering=1");
}
"""
with tempfile.TemporaryDirectory(prefix="ns2-mme-query-dma-") as tmp:
    source=Path(tmp)/"mme_query.cpp"
    source.write_text(cpp)
    for cc in ("g++","clang++"):
        binary=Path(tmp)/(cc+"-query")
        subprocess.run(
            [cc,"-std=c++20","-O1","-g0","-Wall","-Wextra","-Werror",
             "-fsanitize=undefined","-fno-sanitize-recover=all",
             str(source),"-o",str(binary)],check=True,timeout=60)
        result=subprocess.run([str(binary)],capture_output=True,text=True,timeout=30)
        if result.returncode or "NS2_NATIVE_MME_QUERY_DMA_HOST_PASS" not in result.stdout:
            raise RuntimeError(f"{cc}: real MME DMA query ordering source failed:"
                               f"\n{result.stderr[-3000:]}\n{result.stdout[-3000:]}")
        print(cc,result.stdout.strip())
    # Negative mutation: if the strict query fence disappears, dirty query
    # bytes are read before report retirement and the same executable aborts.
    mutant=Path(tmp)/"mme_query_unfenced.cpp"
    assert cpp.count("ReleaseFences(true);")==1
    mutant.write_text(cpp.replace(
        "pusher.system.GPU().Renderer().ReadRasterizer()->ReleaseFences(true);",
        "/* legacy async query release is not a GPU fence */"))
    exe=Path(tmp)/"mme_query_unfenced"
    subprocess.run(["g++","-std=c++20","-O0",str(mutant),"-o",str(exe)],
                   check=True,timeout=60)
    old_run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=30)
    assert old_run.returncode!=0, "missing query GPU retirement was not detected"
    print("NS2_NATIVE_MME_QUERY_DMA_NOFENCE_MUTANT_DETECTED")
    # Old exact-span probe misses the report whose timestamp is read.
    old_span="""                const GPUVAddr query_probe_start =
                    source - (std::min)(source, QueryReportOverlap);
                const std::size_t query_probe_bytes =
                    bytes + static_cast<std::size_t>(source - query_probe_start);
"""
    assert cpp.count(old_span)==1
    mutant=Path(tmp)/"mme_query_exact_span.cpp"
    mutant.write_text(cpp.replace(old_span, """                const GPUVAddr query_probe_start = source;
                const std::size_t query_probe_bytes = bytes;
"""))
    exe=Path(tmp)/"mme_query_exact_span"
    subprocess.run(["g++","-std=c++20","-O0",str(mutant),"-o",str(exe)],
                   check=True,timeout=60)
    old_run=subprocess.run([str(exe)],capture_output=True,text=True,timeout=30)
    assert old_run.returncode!=0, "timestamp-overlap exact-span mutant not rejected"
    print("NS2_NATIVE_MME_QUERY_DMA_EXACT_SPAN_MUTANT_DETECTED")
