// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "cart.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <array>

namespace circuit::gameplay::detail::cart {
using blocks::RailShape;
// The two ends of a rail shape, as offsets from its cell (a raised end a
// block up is -1 at the other end: the shape's low end lies a block down
// from its high one, seen from the cell above).
struct Exits {
    std::array<int, 3> a, b;
};
constexpr Exits exits(RailShape r) {
    switch (r) {
    case RailShape::north_south: return {{0, 0, -1}, {0, 0, 1}};
    case RailShape::east_west: return {{-1, 0, 0}, {1, 0, 0}};
    case RailShape::ascending_east: return {{-1, -1, 0}, {1, 0, 0}};
    case RailShape::ascending_west: return {{-1, 0, 0}, {1, -1, 0}};
    case RailShape::ascending_north: return {{0, 0, -1}, {0, -1, 1}};
    case RailShape::ascending_south: return {{0, -1, -1}, {0, 0, 1}};
    case RailShape::south_east: return {{0, 0, 1}, {1, 0, 0}};
    case RailShape::south_west: return {{0, 0, 1}, {-1, 0, 0}};
    case RailShape::north_west: return {{0, 0, -1}, {-1, 0, 0}};
    case RailShape::north_east: return {{0, 0, -1}, {1, 0, 0}};
    }
    return {{0, 0, -1}, {0, 0, 1}};
}

[[nodiscard]] inline bool improved(const RuleContext& ctx) {
    return ctx.data() && ctx.data()->minecart_improvements;
}

// Pushes the minecarts that the cart `e` touches at `at`, where it arrived with
// `v`, and returns what its own velocity becomes. With the improvements carts
// push each other only on contact, at every step of a move (c_minecart_meeting,
// cart_trains).
contracts::Vec3 touch(RuleContext&, const Entity& e, contracts::Vec3 at, contracts::Vec3 v);
void align(RuleContext&, Entity&);
bool rider_input(RuleContext&, const Entity&, contracts::Vec3&);
void roll(RuleContext&, Entity&, contracts::Vec3&, contracts::Vec3&, contracts::FurnaceCart*, bool&, bool&);

} // namespace circuit::gameplay::detail::cart
