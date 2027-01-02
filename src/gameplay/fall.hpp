// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <cmath>
#include <string_view>

namespace circuit::gameplay::detail {

// The caller supplies the distances actually counted by the version
// and entity. Players can also change their safe distance.
[[nodiscard]] inline double fall_points(double distance, double safe, bool includes_landing, double multiplier = 1.) noexcept {
    const auto excess = (distance - safe) * multiplier;
    return includes_landing ? std::floor(excess) : std::ceil(excess);
}

// What the block that takes a landing makes of the fall: the share of the
// way that counts, blocks added to it and a factor of the points
// (survival/landings, survival/soft_falls).
struct Landing {
    double share{1}, more{}, times{1};
    bool spike{}; // hurts as minecraft:stalagmite
};

// By the name of the block without its namespace. A slime block, which
// takes the whole fall unless the player sneaks, is left to the caller.
[[nodiscard]] inline Landing landing_on(std::string_view block, bool spike_up, bool includes_landing) noexcept {
    if (block == "hay_block" || block == "honey_block") return {1, 0, .2};
    if (block.ends_with("_bed")) return {.5, 0, 1};
    if (block == "pointed_dripstone" && spike_up) return {1, includes_landing ? 2.5 : 2., 2, true};
    return {};
}

} // namespace circuit::gameplay::detail
