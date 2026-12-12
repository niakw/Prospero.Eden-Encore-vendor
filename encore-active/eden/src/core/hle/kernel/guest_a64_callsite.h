// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>

namespace Eden::GuestA64 {

// Decode only the instruction at a faulting thread's saved LR - 4.
// A non-branch instruction does NOT prove that LR identifies the faulting
// branch; it can be an unrelated, older call's return address.
enum class BranchKind : std::uint8_t { Other, BranchRegister, CallRegister, ReturnRegister, DirectCall };
struct Branch {
    BranchKind kind{BranchKind::Other};
    std::uint8_t source_register{0xff};
};
[[nodiscard]] constexpr Branch Decode(std::uint32_t instruction) noexcept {
    // ARM A64 base BR/BLR/RET instruction encodings. Keep authenticated
    // branch variants distinct as "other" rather than misidentifying them.
    constexpr std::uint32_t mask = 0xfffffc1fU;
    const auto opcode = instruction & mask;
    const auto rn = static_cast<std::uint8_t>((instruction >> 5) & 31U);
    if (opcode == 0xd63f0000U) return {BranchKind::CallRegister, rn};
    if (opcode == 0xd61f0000U) return {BranchKind::BranchRegister, rn};
    if (opcode == 0xd65f0000U) return {BranchKind::ReturnRegister, rn};
    if ((instruction & 0xfc000000U) == 0x94000000U)
        return {BranchKind::DirectCall, 0xff};
    return {};
}
// A64 BL encodes a signed 26-bit PC-relative displacement in instruction
// words. Return its ACTUAL destination, not the faulting thread's saved PC.
// Call only after Decode() reports DirectCall. No guest memory access.
[[nodiscard]] constexpr std::uint64_t DirectCallTarget(
    std::uint32_t instruction, std::uint64_t instruction_pc) noexcept {
    const std::int64_t raw = instruction & 0x03ffffffU;
    const std::int64_t words = (raw ^ 0x02000000LL) - 0x02000000LL;
    return instruction_pc + static_cast<std::uint64_t>(words * 4);
}
[[nodiscard]] constexpr const char* Name(BranchKind kind) noexcept {
    switch (kind) {
    case BranchKind::BranchRegister: return "br";
    case BranchKind::CallRegister: return "blr";
    case BranchKind::ReturnRegister: return "ret";
    case BranchKind::DirectCall: return "bl";
    default: return "other";
    }
}
} // namespace Eden::GuestA64
