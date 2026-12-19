// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::animal {

// The opening eye height determines oxygen loss before the ordinary
// hurt and death countdown. The caller must reacquire the entity.
void check_breathing(RuleContext&, const Entity&);

// Cell contact follows movement and the countdown of any prior hit.
void check_floor(RuleContext&, const Entity&, contracts::Vec3 opening);

// A hit can insert items and experience. Do not retain pointers into
// the entity table across these calls.
void hit_environment(RuleContext&, contracts::EntityId, contracts::animal_arrow_event::Environment);
void burn_creature(RuleContext&, contracts::EntityId);
void lava_hurt(RuleContext&, contracts::EntityId);

} // namespace circuit::gameplay::animal
