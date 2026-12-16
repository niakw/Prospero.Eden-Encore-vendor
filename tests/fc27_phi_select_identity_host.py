#!/usr/bin/env python3
"""Compile the selected FC27 Phi tracker, proving a branch-identical Select
is a neutral loop backedge. Negative mutants and changing-arm controls forbid
unsound first-CBUF fallback. Host/IR contract ONLY; no FC27 PS5 image proof.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "encore-active/eden/src/shader_recompiler/ir_opt/texture_pass.cpp").read_text()
fixture = (ROOT / "tests/fixtures/fc27_phi_backedge_owner.cpp").read_text()
begin = ("const IR::Inst* SkipMaskedPhiIdentityAlias(IR::Value value);\n"
         "bool IsUnchangedPhiBackedge(IR::Value incoming, const IR::Inst* phi) {")
end = "\nstd::optional<ConstBufferAddr> TryGetConstBuffer("
assert src.count(begin) == 1
at = src.index(begin)
assert src[at:].count(end) == 1
real = src[at:src.index(end,at)]
assert real.count("case IR::Opcode::SelectU32: {") == 1
assert real.count("SkipMaskedPhiIdentityAlias(lhs) != phi") == 1
assert real.count("SkipMaskedPhiIdentityAlias(rhs) != phi") == 1
assert real.count("        case IR::Opcode::SelectU32: {") == 1
select_start = real.index("        case IR::Opcode::SelectU32: {")
select_stop = real.index("        case IR::Opcode::IMul32:",select_start)
select_case = real[select_start:select_stop]
assert select_case.count("if (lhs != rhs &&") == 1
assert select_case.count("incoming = lhs;") == 1
assert real.count("case IR::Opcode::Phi:") == 0
assert fixture.count("__PRODUCTION_PHI_BACKEDGE__") == 1
assert "IsIdempotentMaskedPhiBackedge" in real
assert real.count("bool IsSeedPreservingSelectPhiBackedge(") == 1
assert "IsSeedPreservingSelectPhiBackedge" in fixture
assert "seeded_select" in fixture
assert real.count("const IR::Inst* SkipMaskedPhiIdentityAlias(") == 2
assert real.count("SkipMaskedPhiIdentityAlias(candidate) == operation") == 1
# One seed alias in the existing masked-backedge proof and one in the
# new independent seeded-Select proof. The two owners must both remain live.
assert real.count("SkipMaskedPhiIdentityAlias(seed)") == 2
assert "wrapped_fixedpoint" in fixture
assert "deep_select" in fixture
assert real.count("case IR::Opcode::UMin32:") == 1
assert "root && SkipMaskedPhiIdentityAlias(arm) == root;" in real
assert real.count("SkipMaskedPhiIdentityAlias(source->Arg(0)) == phi") == 1
assert "alias_cycle" in fixture
assert "SelectU32" in fixture
assert "Value::From(changing)" in fixture

def run(cxx, flags, source, success):
    with tempfile.TemporaryDirectory(prefix="fc27-select-phi-") as root:
        path = Path(root)
        file = path / "test.cpp"
        exe = path / "run"
        file.write_text(fixture.replace("__PRODUCTION_PHI_BACKEDGE__", source))
        compile = subprocess.run(
            [cxx,"-std=c++20",*flags,"-UNDEBUG","-fsanitize=undefined",
             "-fno-sanitize-recover=all",str(file),"-o",str(exe)],
            capture_output=True,text=True,timeout=90)
        assert compile.returncode == 0, (cxx,flags,compile.stderr[-2500:])
        executed = subprocess.run([str(exe)],capture_output=True,text=True,timeout=20)
        if success:
            assert executed.returncode == 0 and "FC27_PHI_INVARIANT_REAL_CPP_PASS" in executed.stdout, (
                cxx,flags,executed.returncode,executed.stderr[-1000:])
        else:
            assert executed.returncode == 17 and "P0_FC27_PHI_INVARIANT_REGRESSION" in executed.stderr, (
                "Legacy Select-cycle regression was NOT detected",cxx,executed.returncode,
                executed.stderr[-1000:])

for cxx in ("g++","clang++"):
    assert shutil.which(cxx), cxx
    for flags in (("-O0",),("-O2",)):
        run(cxx,list(flags),real,True)
# Restore the pre-fix rule: the exact Select case is removed, with
# every other production instruction retained byte-for-byte.
mutant = real[:select_start] + real[select_stop:]
assert mutant != real
run("clang++",["-O2"],mutant,False)
# Old SSA pointer equality incorrectly rejects Select(cond, Identity(Phi),
# ConditionRef(Phi)) even though both arms are invariant. The mutant must
# fail the real branch-alias fixture, while the selected owner must pass.
alias_strict=real.replace("""            if (lhs != rhs &&
                (SkipMaskedPhiIdentityAlias(lhs) != phi ||
                 SkipMaskedPhiIdentityAlias(rhs) != phi)) return false;""",
                         "            if (lhs != rhs) return false;")
assert alias_strict != real
run("clang++",["-O2"],alias_strict,False)
# Force the old direct-Inst assumption into the real owner, leaving the
# rest of the selected C++ untouched. The wrapped fixed-point cases must
# fail against this mutant, while changing masks remain rejected.
alias_mutant = real
for before, after in (
    ("const auto* operation = SkipMaskedPhiIdentityAlias(incoming);",
     "const auto* operation = incoming.TryInstRecursive();"),
    ("const auto* source = SkipMaskedPhiIdentityAlias(seed);",
     "const auto* source = seed.TryInstRecursive();"),
    ("if (SkipMaskedPhiIdentityAlias(candidate) == operation) {",
     "if (candidate.TryInstRecursive() == operation) {"),
):
    assert alias_mutant.count(before) == 1, before
    alias_mutant = alias_mutant.replace(before, after)
assert alias_mutant != real
run("clang++",["-O2"],alias_mutant,False)
# A regression disabling exactly this new induction must fail the positive
# seeded-select witness without weakening existing dynamic-arm negatives.
seed_mutant=real
needle="""        if ((self_left && same_seed(right)) ||
            (self_right && same_seed(left)) ||
            (same_seed(left) && same_seed(right)))
            return true;"""
assert seed_mutant.count(needle) == 1
seed_mutant=seed_mutant.replace(needle,needle.replace("return true;","return false;"))
run("clang++",["-O2"],seed_mutant,False)
# Reject the old accidental equality of two exhausted alias walks.
null_alias_mutant = real.replace(
    "return root && SkipMaskedPhiIdentityAlias(arm) == root;",
    "return SkipMaskedPhiIdentityAlias(arm) == root;")
assert null_alias_mutant != real
run("clang++",["-O2"],null_alias_mutant,False)
# A regression dropping idempotent loop-carried operators must fail the
# production IR witnesses, including aliases of the same original Phi.
idempotent_mutant = real.replace(
    "if (SkipMaskedPhiIdentityAlias(source->Arg(0)) == phi &&",
    "if (false && SkipMaskedPhiIdentityAlias(source->Arg(0)) == phi &&")
assert idempotent_mutant != real
run("clang++",["-O2"],idempotent_mutant,False)
print("FC27_SELECT_PHI_BACKEDGE_REAL_CPP_PASS clang=2 gcc=2 old_mutant=DETECTED "
      "masked_alias_mutant=DETECTED select_alias_mutant=DETECTED seeded_select_mutant=DETECTED deep_alias_mutant=DETECTED "
      "idempotent_phi_mutant=DETECTED changing_select=REJECTED PS5_GAMEPLAY=NOT_TESTED")
