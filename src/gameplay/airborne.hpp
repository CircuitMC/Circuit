// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "hostile.hpp"

namespace circuit::gameplay::detail {

// Launching a fireball or dropping a player's inventory can relocate
// the entity table. Reacquire the actor before steering it.
void prepare_airborne_attack(RuleContext&, Entity&, HostileProfile, std::optional<contracts::Vec3> prey);
void steer_airborne(RuleContext&, Entity&, HostileProfile, std::optional<contracts::Vec3> prey,
                    contracts::Vec3& velocity);

} // namespace circuit::gameplay::detail
