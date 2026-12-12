// SPDX-License-Identifier: GPL-3.0-or-later
#include <cassert>
#include <thread>
#include "video_core/renderer_vulkan/guest_shader_retry_policy.h"

using Vulkan::GuestShaderRetryPolicy::BeginFirstUse;
using Vulkan::GuestShaderRetryPolicy::DeterministicFailure;
using Vulkan::GuestShaderRetryPolicy::MayRetry;
using Vulkan::GuestShaderRetryPolicy::ObserveFailure;

static_assert(DeterministicFailure("Cyclic bindless handle expression is not implemented"));
static_assert(!DeterministicFailure("Unable to read guest memory"));
static_assert(!DeterministicFailure("Cyclic bindless handle expression changed"));
static_assert(!DeterministicFailure(""));

int main() {
    // All 20 captured FC27 retries of precisely this deterministic error
    // failed. Prohibit only that second translation, not any other retry.
    BeginFirstUse();
    assert(MayRetry());
    ObserveFailure("Cyclic bindless handle expression is not implemented");
    assert(!MayRetry());
    BeginFirstUse();
    assert(MayRetry());
    ObserveFailure("Shader not ready");
    assert(MayRetry());
    ObserveFailure("Cyclic bindless handle expression is not implemented");
    assert(!MayRetry());
    // Background prewarm worker's failure never poisons this thread.
    std::thread worker([] {
        BeginFirstUse();
        assert(MayRetry());
        ObserveFailure("Cyclic bindless handle expression is not implemented");
        assert(!MayRetry());
    });
    worker.join();
    BeginFirstUse();
    assert(MayRetry());
    return 0;
}
