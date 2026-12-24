// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/trace.hpp>
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::animal {

// Fire:-1s and Fire:0s are distinguishable idle states in 769.
// A positive counter replaces either, even on a hit after the mob ran.
inline void note_ignition(Entity& body) {
    if (body.kind == EntityKind::witch) body.mob().edit_witch().cooled = false;
    if (equipped_kind(body.kind)) body.mob().edit_equipped().cooled = false;
    if (body.kind == EntityKind::breeze) body.mob().edit_breeze().cooled = false;
    else if (body.kind == EntityKind::cat) body.mob().edit_cat().cooled = false;
    else if (body.village_family()) body.edit_resident().cooled = false;
}

[[nodiscard]] constexpr bool immune_to_fire(EntityKind kind) noexcept {
    return kind == EntityKind::zombified_piglin || kind == EntityKind::magma_cube ||
           kind == EntityKind::wither_skeleton || kind == EntityKind::wither || kind == EntityKind::warden ||
           kind == EntityKind::blaze || kind == EntityKind::ghast || kind == EntityKind::strider;
}

// The opening eye height determines oxygen loss before the ordinary
// hurt and death countdown. The caller must reacquire the entity.
void check_breathing(RuleContext&, const Entity&);

// Cell contact follows movement and the countdown of any prior hit.
void check_floor(RuleContext&, const Entity&, contracts::Vec3 opening);

// A hit can insert items and experience. Do not retain pointers into
// the entity table across these calls.
void hit_environment(RuleContext&, contracts::EntityId, contracts::animal_arrow_event::Environment, bool soul = false);
void burn_creature(RuleContext&, contracts::EntityId);
void lava_hurt(RuleContext&, contracts::EntityId);
void conduit_hit(RuleContext&, contracts::EntityId);

} // namespace circuit::gameplay::animal
