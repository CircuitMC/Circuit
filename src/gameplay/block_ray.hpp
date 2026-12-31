// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <optional>
#include <functional>
#include <string_view>

namespace circuit::gameplay::detail {

struct BlockIntersection {
    contracts::Vec3 at;
    contracts::BlockPos block;
    int axis{}; // X, Y or Z
    double fraction{};
    bool border{}; // the world border, and no block: `block` is the cell inside it
};

// `outline` is an item ray at what a player's look meets, which is more than
// what stops a body: grass, torches, signs.
enum class RayPurpose { projectile, item, outline };
// Item rays also stop at the first unknown cell. That cell cannot be a target.
std::optional<BlockIntersection> first_block(RuleContext&, contracts::Vec3 from, contracts::Vec3 to, RayPurpose);

// What stops a projectile: a block, or the world border that it would leave.
// One that flies outside passes freely, also back in.
std::optional<BlockIntersection> flight_stop(RuleContext&, contracts::Vec3 from, contracts::Vec3 to);

// Whether nothing with a collision box stands between two points: a player
// sees past grass and water, and not through glass or leaves.
bool clear_view(contracts::Vec3 from, contracts::Vec3 to, const contracts::VersionBundle&, const std::function<BlockState(BlockPos)>&);

// Share item targeting with the session's per-turn brush input. The
// observer supplies its committed view, including any frozen edits.
std::optional<contracts::BlockHit> brush_hit(contracts::Vec3 eye, float yaw, float pitch, double reach,
                                              const contracts::VersionBundle&, const std::function<BlockState(BlockPos)>&);

} // namespace circuit::gameplay::detail
