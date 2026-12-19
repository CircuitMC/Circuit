// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cstdint>

namespace circuit::runtime {
// The same digest is used on the wire and when resolving the biome at a block.
[[nodiscard]] std::int64_t hashed_world_seed(std::uint64_t seed);
} // namespace circuit::runtime
