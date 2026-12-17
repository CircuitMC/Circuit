// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <optional>

namespace circuit::gameplay::detail {

struct BlockIntersection {
    contracts::Vec3 at;
    contracts::BlockPos block;
    int axis{}; // X, Y or Z
    double fraction{};
};

enum class RayPurpose { projectile, item };
// Item rays also stop at the first unknown cell. That cell cannot be a target.
std::optional<BlockIntersection> first_block(RuleContext&, contracts::Vec3 from, contracts::Vec3 to, RayPurpose);

} // namespace circuit::gameplay::detail
