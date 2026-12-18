// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cmath>

// Geometry for an ordinary End portal and one small dropped item. The
// caller selects actual portal cells and provides a resolved movement
// with valid coordinates. World updates and the cooldown belong to the
// entity turn, including a possible entry remembered from the last turn.
namespace circuit::gameplay::detail {
enum class ItemPath { straight, separate_axes };

// One release sweeps a segment. The next applies Y first and then
// the greater horizontal displacement, with X first on a tie.
template <typename Hit>
bool item_path(contracts::Vec3 a, contracts::Vec3 b, ItemPath path, Hit hit) {
    if (path == ItemPath::straight || a == b) return hit(a, b);
    const contracts::Vec3 vertical{a.x, b.y, a.z};
    const auto x_first = std::abs(b.x - a.x) >= std::abs(b.z - a.z);
    const auto side = x_first ? contracts::Vec3{b.x, b.y, a.z} : contracts::Vec3{a.x, b.y, b.z};
    return (a != vertical && hit(a, vertical)) ||
           (vertical != side && hit(vertical, side)) ||
           (side != b && hit(side, b));
}

[[nodiscard]] bool touches_end_portal(contracts::BlockPos portal, contracts::Vec3 start, contracts::Vec3 end,
                                      ItemPath path) noexcept;
} // namespace circuit::gameplay::detail
