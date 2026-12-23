// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string_view>

namespace Vulkan::GuestShaderRetryPolicy {

// A byte-identical shader key cannot make an unsupported IR cycle
// implement itself after a two-second delay. All other failures keep their
// existing one-shot recovery opportunity (including transient resources).
[[nodiscard]] constexpr bool DeterministicFailure(std::string_view reason) noexcept {
    return reason == "Cyclic bindless handle expression is not implemented";
}

// First-use shader translation and its exception handler run on the SAME
// pipeline-owner thread. A retry/reentrant call explicitly resets this bit.
// No global title-specific denylist, cache-format change or GPU hot-path hash.
inline thread_local bool deterministic_failure_on_this_thread = false;

inline void BeginFirstUse() noexcept {
    deterministic_failure_on_this_thread = false;
}
inline void ObserveFailure(std::string_view reason) noexcept {
    deterministic_failure_on_this_thread |= DeterministicFailure(reason);
}
[[nodiscard]] inline bool MayRetry() noexcept {
    return !deterministic_failure_on_this_thread;
}

} // namespace Vulkan::GuestShaderRetryPolicy
