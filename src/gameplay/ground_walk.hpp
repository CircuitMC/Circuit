// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

struct GroundWalker {
    float width, height, speed;
    double follow;
};

// Heading zero requests a new plan. Recheck every cached edge against the
// caller's dimension. A failed walk never applies an impulse.
[[nodiscard]] bool steer_ground(RuleContext&, Entity&, GroundWalker, contracts::BlockPos goal,
                                std::uint8_t& heading, float& yaw, contracts::Vec3& velocity,
                                bool wall_pursuit = false);
void roam_ground(RuleContext&, Entity&, GroundWalker, float& yaw, float& head_yaw, contracts::Vec3& velocity);
[[nodiscard]] bool can_approach(RuleContext&, contracts::BlockPos start, contracts::BlockPos goal, bool child);
void cancel_roam(Entity&);
void advance_roam(Entity&);

} // namespace circuit::gameplay::detail
