// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

[[nodiscard]] inline unsigned slime_damage(const Entity& actor) noexcept {
    const auto size = actor.mob().slime.size;
    return actor.kind == EntityKind::magma_cube ? size + 2 : size == 1 ? 0 : size;
}

void slime_sound(RuleContext&, Entity&, contracts::slime_sound::Action, contracts::Vec3 at);
void steer_slime(RuleContext&, Entity&, float speed, contracts::Vec3& motion, bool fluid, bool pursuing);

} // namespace circuit::gameplay::detail
