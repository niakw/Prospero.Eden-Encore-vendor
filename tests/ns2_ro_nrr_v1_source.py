#!/usr/bin/env python3
"""Check the selected NS2 NRR runtime contract without revision/hash receipts."""
from pathlib import Path

R = Path(__file__).resolve().parents[1]
ro_source = (R / "encore-active/eden/src/core/hle/service/ro/ro.cpp").read_text()

# Switch 2 extends the NRR certification/signature layout, but the discriminator
# is the process ABI (NPDM), never a byte inside m_key_generation.
for expected in (
    'const bool is_switch2_nrr = process->IsSwitch2();',
    'is_switch2_nrr ? 0x4c0 : 0x340',
    'sizeof(NrrHeader) + (is_switch2_nrr ? 0x180 : 0)',
    'hash_count <= (nrr_size - hash_offset) / sizeof(Sha256Hash)',
    'constexpr u64 MaxNrrHashes = 0x10000',
    'catch (const std::bad_alloc&)',
    'context->SetNrrInfoInUse(nrr_info, true)',
):
    assert expected in ro_source, expected

assert 'prefix[5]' not in ro_source
marker = ro_source.index("// Switch 2 NRRs insert")
assert ro_source.index("if (!hashes.empty())", marker) < ro_source.index(
    "context->SetNrrInfoInUse(nrr_info, true);", marker
)
print("NS2_RO_NRR_V1_SOURCE_PASS hash_table_bounded=1 abi_from_process=1")
