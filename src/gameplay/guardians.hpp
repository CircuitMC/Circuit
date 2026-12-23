// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::guardians {
[[nodiscard]] constexpr bool aquatic(EntityKind kind) noexcept {
    return kind == EntityKind::guardian || kind == EntityKind::elder_guardian;
}
void turn(RuleContext&, EntityId);
void swim(RuleContext&, Entity&, contracts::Vec3&, bool submerged);
void fire(RuleContext&, const Entity&, contracts::PlayerKey, float damage, Harm);
void retaliate(RuleContext&, const Entity&, contracts::PlayerKey);
} // namespace circuit::gameplay::detail::guardians
