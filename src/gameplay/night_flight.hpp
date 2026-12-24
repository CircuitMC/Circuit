// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::night_flight {
void sunlight(RuleContext&, Entity&);
[[nodiscard]] contracts::Vec3 turn(RuleContext&, EntityId);
void steer(Entity&, contracts::Vec3& motion, contracts::Vec3 waypoint);
void wall(Entity&);
} // namespace circuit::gameplay::detail::night_flight
