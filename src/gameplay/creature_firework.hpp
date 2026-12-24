// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// The caller checks radius and occlusion. At exactly five blocks a
// zero-point burst still makes contact and can push the target.
[[nodiscard]] bool hit_creature_firework(RuleContext&, const Entity& victim, const Entity& rocket, float damage);

} // namespace circuit::gameplay::detail
