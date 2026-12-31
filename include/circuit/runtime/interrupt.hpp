// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <atomic>
#include <stdexcept>

namespace circuit::runtime {

// Thrown out of the construction of an engine whose owner gave it up.
struct Interrupted : std::runtime_error {
    Interrupted() : std::runtime_error("interrupted") {}
};

// Called once for each record of a large state.
inline void poll(const std::atomic<bool>* interrupt) {
    if (interrupt && interrupt->load(std::memory_order_relaxed)) throw Interrupted();
}

} // namespace circuit::runtime
