// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// Applies movement input after buoyancy and before collision and drag.
void steer_swimmer(Entity&, Vec3& velocity, int protocol, double goal_speed) noexcept;
void navigate_water(RuleContext&, Entity&, Vec3& velocity);

} // namespace circuit::gameplay::detail
