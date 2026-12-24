// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/version.hpp>
#include <algorithm>

namespace circuit::gameplay {

// An entity can leave the blocks of its level in both directions, but a
// saved one stays within these bounds. Whatever would climb past the upper
// one waits there until it falls.
constexpr double entity_floor(const contracts::WorldShape& shape) noexcept { return static_cast<double>(shape.min_y) - 131072.0; }
constexpr double entity_ceiling(const contracts::WorldShape& shape) noexcept {
    return static_cast<double>(shape.min_y) + shape.height + 4096.0;
}
constexpr double entity_height(const contracts::WorldShape& shape, double y, double margin = 0.0) noexcept {
    return std::clamp(y, entity_floor(shape), entity_ceiling(shape) + margin - 0x1p-10);
}
// The longest fall that a saved entity can have: the whole way from the
// ceiling to the floor of the lowest level. A longer one is not counted.
inline constexpr double fall_limit = 131072.0 + 256.0 + 4096.0;
// The distance after another step down. Worlds from before the limit may
// hold more, up to the height of their level, and keep it.
[[nodiscard]] constexpr double longer_fall(double fall, double drop) noexcept {
    return fall >= fall_limit ? fall : std::min(fall + drop, fall_limit);
}
// Whether an entity may appear, stay or be carried at a height. The build
// limits bound blocks only. Rule sets before v15 kept entities inside them.
[[nodiscard]] inline bool entity_level(const contracts::VersionBundle& bundle, const contracts::WorldShape& shape, double y) noexcept {
    return shape.contains_position_y(y) || (bundle.rules && bundle.rules->id == contracts::portal_rules &&
                                            y >= entity_floor(shape) && y < entity_ceiling(shape));
}

} // namespace circuit::gameplay
