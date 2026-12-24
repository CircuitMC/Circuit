// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace circuit::gameplay {

// One block a grown feature leaves in a live world.
struct GrownBlock {
    contracts::BlockPos pos;
    BlockState state;
    std::shared_ptr<const BlockEntity> object{}; // with its contents, such as a nest with bees
    bool operator==(const GrownBlock&) const = default;
};

// Grows one configured feature (a tree, a huge mushroom) at a cell. It reads
// the world only through the callback and changes nothing but the random
// state, so the caller decides how to write the result. The caller clears the
// sapling from what `read` returns. Every cell appears once, grouped by
// column, and leaves carry their distance to the nearest log. No value: the feature found no room. The
// random state has then advanced as well.
using GrowthRead = std::function<BlockState(contracts::BlockPos)>;
using Growth = std::function<std::optional<std::vector<GrownBlock>>(
    contracts::BlockPos, const GrowthRead&, LevelRandom&)>;

} // namespace circuit::gameplay
