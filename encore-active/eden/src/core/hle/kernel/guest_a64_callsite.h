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
