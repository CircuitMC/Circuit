// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "path_search.hpp"
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/physics.hpp>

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
// The same toward something that can move. The way is kept in the creature's
// trip: it is planned again when the goal has moved two blocks, when the
// creature enters another cell, and a second after a search that found
// nothing nearer.
void pursue_ground(RuleContext&, Entity&, GroundWalker, contracts::BlockPos goal, float& yaw, contracts::Vec3& velocity,
                   bool wall_pursuit = false);
void roam_ground(RuleContext&, Entity&, GroundWalker, float& yaw, float& head_yaw, contracts::Vec3& velocity);
// Whether a box meets the shape of a block or a boat.
[[nodiscard]] bool in_blocks(RuleContext&, const physics::Aabb&);
// A villager or piglin that a closed door on its way stops opens it by hand.
void open_ahead(RuleContext&, const Entity&, contracts::Vec3 feet);
// What it climbs without a jump, in blocks.
[[nodiscard]] float climbing_step(EntityKind) noexcept;
// Whether it is a living walker that climbs small steps.
[[nodiscard]] bool ground_climber(const Entity&) noexcept;
// Whether it swims up in water instead of walking on the bottom.
[[nodiscard]] bool swims_up(EntityKind) noexcept;
[[nodiscard]] PathBody path_body(RuleContext&, const Entity&, GroundWalker);
[[nodiscard]] bool can_approach(RuleContext&, const Entity&, contracts::BlockPos start, contracts::BlockPos goal, bool child);
void cancel_roam(Entity&);
void advance_roam(Entity&);

} // namespace circuit::gameplay::detail
