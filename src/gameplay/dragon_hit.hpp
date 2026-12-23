// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
enum class DragonImpact { melee, arrow, explosion, crystal, command, trident, fireball };
void dragon_phase(RuleContext&, Entity&, DragonPhase);
bool damage_dragon(RuleContext&, EntityId target, float amount, bool head,
                   DragonImpact, contracts::PlayerKey attacker, EntityId source = {});
void dragon_lost_crystal(RuleContext&, Entity&, const Entity& crystal, contracts::PlayerKey attacker);
} // namespace circuit::gameplay::detail
