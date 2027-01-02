// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <atomic>
#include <cstddef>

namespace circuit::gameplay {

// The bytes that several caches keep between them.
struct CachePool {
    std::size_t limit;
    std::atomic<std::size_t> used{};
};

} // namespace circuit::gameplay
