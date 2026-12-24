// SPDX-License-Identifier: AGPL-3.0-only
#include "portal_item.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace circuit::gameplay::detail {
namespace {
using Position = std::array<double, 3>;

// At rest, cell enumeration distinguishes the neighbours of a float
// margin even though both the motion and the box use doubles.
constexpr double margin = 1e-5f;
// Bracketed by consecutive double displacements in the axial probe.
// Both factors and the multiplication are binary32.
constexpr double step_squared = 0.99999f * 0.99999f;
constexpr std::size_t axes = 3;

bool spans(double corner, double cell, double side) noexcept {
    return corner + margin < cell + 1. && corner + side - margin >= cell;
}

// A long move may have visited the cell even when it finishes
// outside. Only crossings at one of this cell's faces can introduce
// it. Start in the lower corner's cell and check the other two axes
// at each crossing. Walking the entire grid is unnecessary.
bool visits(const Position& cell, const Position& a, const Position& b, const Position& delta, const Position& size) noexcept {
    if (spans(b[0], cell[0], size[0]) && spans(b[1], cell[1], size[1]) && spans(b[2], cell[2], size[2])) return true;
    const auto distance = delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2];
    if (distance < step_squared) return false;
    for (std::size_t i = 0; i < axes; ++i) {
        if (delta[i] == 0.) continue;
        // Crossing the high face in the positive direction takes
        // the entire body out of the cell.
        const int faces = delta[i] < 0. ? 2 : 1;
        for (int face = 0; face != faces; ++face) {
            const double at = (cell[i] + face - (a[i] + margin)) / delta[i];
            if (!(at > 0. && at <= 1.)) continue;
            const auto j = (i + 1) % axes, k = (i + 2) % axes;
            if (spans(a[j] + at * delta[j], cell[j], size[j]) && spans(a[k] + at * delta[k], cell[k], size[k])) return true;
        }
    }
    return false;
}

bool leg(const Position& cell, const Position& a, const Position& b, const Position& size) noexcept {
    const Position delta{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    if (!visits(cell, a, b, delta, size)) return false;
    // Expand the contact slab by the size of the body so we can intersect
    // a segment. Starting exactly on an open face and exiting through
    // the opposite side on the same move gives no positive entry.
    const Position lo{-size[0], 0.375 - size[1], -size[2]};
    constexpr Position hi{1., 0.75, 1.};
    bool initial = true, terminal = true;
    double arrival = -std::numeric_limits<double>::infinity();
    double departure = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < axes; ++i) {
        const double low = cell[i] + lo[i], high = cell[i] + hi[i];
        const bool starts = low <= a[i] && a[i] < high;
        initial = initial && starts;
        terminal = terminal && low <= b[i] && b[i] < high;
        if (delta[i] == 0.) {
            if (!starts) return false;
            continue;
        }
        const double u = (low - a[i]) / delta[i], v = (high - a[i]) / delta[i];
        arrival = std::max(arrival, std::min(u, v));
        departure = std::min(departure, std::max(u, v));
    }
    return initial || terminal || (arrival > 0. && arrival < 1. && arrival < departure);
}

Position corner(contracts::Vec3 feet, PortalBody body) noexcept {
    return {feet.x - body.width / 2, feet.y + body.bottom, feet.z - body.width / 2};
}
} // namespace

bool touches_nether_cell(contracts::BlockPos portal, contracts::Vec3 start, contracts::Vec3 end, bool include_start,
                         PortalBody body) noexcept {
    const Position cell{double(portal.x), double(portal.y), double(portal.z)};
    const Position size{body.width, body.height, body.width};
    const auto a = corner(start, body), b = corner(end, body);
    return (include_start && spans(a[0], cell[0], size[0]) && spans(a[1], cell[1], size[1]) && spans(a[2], cell[2], size[2])) ||
           visits(cell, a, b, {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, size);
}

bool touches_end_portal(contracts::BlockPos portal, contracts::Vec3 start, contracts::Vec3 end, ItemPath path,
                        PortalBody body) noexcept {
    const Position cell{double(portal.x), double(portal.y), double(portal.z)};
    return item_path(start, end, path, [&](contracts::Vec3 from, contracts::Vec3 to) {
        return leg(cell, corner(from, body), corner(to, body), {body.width, body.height, body.width});
    });
}
} // namespace circuit::gameplay::detail
