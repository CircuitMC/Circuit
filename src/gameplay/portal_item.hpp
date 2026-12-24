// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cmath>

// Geometry for a portal and one travelling body. The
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

// A body relative to its feet. A wind charge reaches below them.
struct PortalBody {
    double width = 0.25, height = 0.25, bottom = 0.;
};

// For the Nether, the entire block is active. Newer movement records
// also include a departure cell on a short step.
[[nodiscard]] bool touches_nether_cell(contracts::BlockPos portal, contracts::Vec3 start, contracts::Vec3 end,
                                       bool include_start, PortalBody body = {}) noexcept;
[[nodiscard]] bool touches_end_portal(contracts::BlockPos portal, contracts::Vec3 start, contracts::Vec3 end,
                                      ItemPath path, PortalBody body = {}) noexcept;
} // namespace circuit::gameplay::detail
