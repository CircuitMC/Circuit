// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>

namespace circuit::gameplay::detail {

// What a scheduled block tick does in a block without a type of its own.
// This is the only list: the tick dispatches on it, and a saved tick is
// valid exactly for the blocks it names, so a block that schedules a tick
// cannot be left out of the check a world is loaded with.
enum class BlockJob : std::uint8_t {
    none,
    tripwire, command, scaffold, sensor, shrieker, catalyst,
    rod, bubble, support, dripleaf, farmland, fire, nest, dried_ghast,
    frosted_ice, leaves, dripstone, cauldron, eyeblossom, growth, falling,
};

// `current` selects the blocks that only the newest rule set runs.
[[nodiscard]] BlockJob block_job(BlockState, bool current);

} // namespace circuit::gameplay::detail
