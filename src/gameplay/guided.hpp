// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::guided {

// Accepted contacts share the same break cue regardless of which
// projectile caused them. A direct swing additionally carries charge.
bool intercept(RuleContext&, EntityId, bool hand = false, bool strong = false);
void advance(RuleContext&, Entity&);
void redirect(RuleContext&, Entity&, contracts::Vec3 next);
bool shoot(RuleContext&, const Entity&, contracts::Vec3 origin, contracts::Vec3 destination,
           contracts::PlayerKey target, bool blue = false);
void affect(LivingState&, bool skull, int difficulty);
void reward(RuleContext&, EntityId shooter);
void struck(RuleContext&, const Entity& source, EntityId victim, EntityId shooter);

} // namespace circuit::gameplay::detail::guided
