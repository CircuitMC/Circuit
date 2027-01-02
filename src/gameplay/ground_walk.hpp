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
// One turn of a way from the middle of one cell to that of the next, as near to
// the goal as it leads. False: it ended, or there is none.
[[nodiscard]] bool walk_middles(RuleContext&, Entity&, GroundWalker, contracts::BlockPos goal, float& yaw, contracts::Vec3& velocity);
// The same, with the cell it walks to in the hands of the caller: none before
// the first. With `beside` the way ends in a cell next to the goal.
[[nodiscard]] bool walk_cells(RuleContext&, Entity&, GroundWalker, contracts::BlockPos goal, std::optional<contracts::BlockPos>& next,
                              bool beside, float& yaw, contracts::Vec3& velocity);
// The next point of a way through water or air, or the goal itself in the last
// cells; none where nothing nearer can be reached. The trip holds the next
// cell. It is planned again there, and after a second.
enum class Medium : std::uint8_t { water, air };
[[nodiscard]] std::optional<contracts::Vec3> next_stop(RuleContext&, Entity&, GroundWalker, contracts::Vec3 goal, Medium);
// The same for the last blocks to a mate after the birth, whose cell the trip
// holds.
[[nodiscard]] std::optional<contracts::Vec3> last_leg(RuleContext&, Entity&, GroundWalker, Medium);
// Whether a parent is still on that way.
[[nodiscard]] bool finishing(const Entity&);
// Sends a parent on to the place of the other one after the birth.
void finish_courtship(RuleContext&, Entity&, contracts::Vec3 mate);
// One turn toward that point: the same push along the ground whatever the
// slope, and another one up or down.
void glide(contracts::Vec3 from, contracts::Vec3 to, double level, double rise, float& yaw, contracts::Vec3& velocity);
void roam_ground(RuleContext&, Entity&, GroundWalker, float& yaw, float& head_yaw, contracts::Vec3& velocity);
// Whether a box meets the shape of a block or a boat.
[[nodiscard]] bool in_blocks(RuleContext&, const physics::Aabb&);
// What it climbs without a jump, in blocks.
[[nodiscard]] float climbing_step(const Entity&) noexcept;
// Whether it is a living walker that climbs small steps.
[[nodiscard]] bool ground_climber(const Entity&) noexcept;
// Whether it swims up in water instead of walking on the bottom.
[[nodiscard]] bool swims_up(EntityKind) noexcept;
[[nodiscard]] PathBody path_body(RuleContext&, const Entity&, GroundWalker);
[[nodiscard]] bool can_approach(RuleContext&, const Entity&, contracts::BlockPos start, contracts::BlockPos goal, bool child);
// A creature at a door stays there: door_breaking ends that.
void cancel_roam(Entity&);
void advance_roam(Entity&);

} // namespace circuit::gameplay::detail
