// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

void run_fireball(RuleContext&, contracts::EntityId, Entity&);

// Direction is the aim point minus the spawn position. A successful
// insertion can relocate the caller's dragon reference.
[[nodiscard]] bool launch_mob_fireball(RuleContext&, const Entity& mob, contracts::Vec3 muzzle,
                                       contracts::Vec3 direction);
[[nodiscard]] bool launch_dragon_fireball(RuleContext&, const Entity& dragon, contracts::Vec3 muzzle,
                                          contracts::Vec3 direction);
[[nodiscard]] contracts::EntityId launch_dragon_breath(RuleContext&, const Entity& dragon,
                                                       contracts::Vec3 center);

} // namespace circuit::gameplay::detail
