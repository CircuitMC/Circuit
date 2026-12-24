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

enum class RayPurpose { projectile, item };
// Item rays also stop at the first unknown cell. That cell cannot be a target.
std::optional<BlockIntersection> first_block(RuleContext&, contracts::Vec3 from, contracts::Vec3 to, RayPurpose);

// What stops a projectile: a block, or the world border that it would leave.
// One that flies outside passes freely, also back in.
std::optional<BlockIntersection> flight_stop(RuleContext&, contracts::Vec3 from, contracts::Vec3 to);

// Share item targeting with the session's per-turn brush input. The
// observer supplies its committed view, including any frozen edits.
std::optional<contracts::BlockHit> brush_hit(contracts::Vec3 eye, float yaw, float pitch, double reach,
                                              std::string_view release, const std::function<BlockState(BlockPos)>&);

} // namespace circuit::gameplay::detail
