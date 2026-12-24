// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
// What sensors hear of a body that arrives at `position` after moving by
// `moved`, which its own position does not show yet: that it entered water, and
// that it landed (sensor_works).
void hear_splash(RuleContext& ctx, const Entity& e, contracts::Vec3 position, contracts::Vec3 moved);
void hear_landing(RuleContext& ctx, const Entity& e, contracts::Vec3 position, contracts::Vec3 moved);
}
