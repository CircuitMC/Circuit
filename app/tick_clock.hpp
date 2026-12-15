// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <chrono>

namespace circuit::app {

// Keep the original cadence across short stalls. Beyond the first
// server's limit of 40 full ticks, restart the wall clock schedule.
// A missed deadline never skips an input batch or a simulation step.
constexpr auto next_tick(std::chrono::steady_clock::time_point scheduled,
                         std::chrono::steady_clock::time_point started) noexcept {
    constexpr auto period = std::chrono::milliseconds(50);
    if ((started - scheduled) / period > 40) scheduled = started;
    return scheduled + period;
}

} // namespace circuit::app
