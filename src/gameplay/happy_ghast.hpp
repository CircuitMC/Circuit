// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::happy {
// Independent of ground pathfinding. A controlled mount moves exclusively
// through the driver's vehicle packets, including while the world is frozen.
void advance(RuleContext&, Entity&);
[[nodiscard]] bool stationary(const Entity&);
void steer(RuleContext&, Entity&, contracts::Vec3& velocity);
} // namespace circuit::gameplay::detail::happy
