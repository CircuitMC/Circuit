// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <circuit/contracts/border.hpp>
#include <circuit/gameplay/physics.hpp>
#include <algorithm>
#include <cmath>
#include <optional>
#include <string_view>

// Where a new body appears around the world spawn (both official servers,
// travel/landing). `cell` returns nothing for a column that is not loaded.
namespace circuit::gameplay::detail::spawn_ground {

// The game sets no limit (200 is recorded). This one bounds the search.
inline constexpr int widest_radius = 256;

// The top of the highest block with a collision shape. A fluid above it, or a
// block there without a full top such as a slab, a carpet or a fence, rules the column out.
template<class Cell>
std::optional<int> floor(const contracts::WorldShape& shape, std::string_view release, int x, int z, const Cell& cell) {
    for (int y = shape.min_y + shape.height - 1; y >= shape.min_y; --y) {
        const auto state = cell(BlockPos{x, y, z});
        if (!state) return {};
        if (state->is_air()) continue;
        if (holds_water_fluid(*state) || is_lava(*state)) return {};
        const auto boxes = physics::collision_boxes(*state, release);
        if (boxes.empty()) continue;
        const bool full = std::ranges::any_of(boxes, [](const auto& b) {
            return b.min_x <= 0 && b.max_x >= 1 && b.min_z <= 0 && b.max_z >= 1 && b.max_y >= 1;
        });
        return full ? std::optional{y + 1} : std::nullopt;
    }
    return {};
}

// Without a fit column the body stays at the spawn itself and rises by whole
// blocks out of whatever it would be stuck in. Water and lava do not lift it.
template<class Cell>
int lifted(const contracts::WorldShape& shape, std::string_view release, BlockPos home, const Cell& cell) {
    const auto stuck = [&](int feet) {
        for (int y = feet - 1; y <= feet + 1; ++y) {
            if (y < shape.min_y || y >= shape.min_y + shape.height) continue;
            const auto state = cell(BlockPos{home.x, y, home.z});
            if (!state || state->is_air()) continue;
            for (const auto& b : physics::collision_boxes(*state, release))
                if (b.max_x > .2 && b.min_x < .8 && b.max_z > .2 && b.min_z < .8 &&
                    y + b.max_y > feet && y + b.min_y < feet + 1.8) return true;
        }
        return false;
    };
    int y = home.y;
    while (y < shape.min_y + shape.height && stuck(y)) ++y;
    return y;
}

// Every column of the square is tried once, from a random one on. The world
// border cuts the radius to its distance from the spawn, but not below one.
template<class Cell, class Draw>
contracts::Vec3 landing(const contracts::WorldShape& shape, std::string_view release, BlockPos home, int radius,
                        const contracts::BorderEdges& border, const Cell& cell, const Draw& draw) {
    radius = std::clamp(radius, 0, widest_radius);
    const double edge = std::floor(border.distance(home.x, home.z));
    if (edge < radius) radius = std::max(1, static_cast<int>(edge));
    const int side = 2 * radius + 1, count = side * side;
    constexpr int stride = 2003; // prime, and no factor of any count
    const int first = count > 1 ? static_cast<int>(draw(static_cast<std::uint32_t>(count))) : 0;
    for (int i = 0; i < count; ++i) {
        const int n = static_cast<int>((first + std::int64_t{i} * stride) % count);
        const int x = home.x + n % side - radius, z = home.z + n / side - radius;
        if (const auto y = floor(shape, release, x, z, cell)) return {x + .5, double(*y), z + .5};
    }
    return {home.x + .5, double(lifted(shape, release, home, cell)), home.z + .5};
}
} // namespace circuit::gameplay::detail::spawn_ground
