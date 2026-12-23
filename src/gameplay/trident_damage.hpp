// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// Damage and attribution only. The caller owns the collision response,
// impact sound and the remaining lifetime of the projectile.
[[nodiscard]] bool hit_trident_creature(RuleContext& ctx, const Entity& target,
                                        const Entity& spear, contracts::Vec3 impact);
[[nodiscard]] bool hit_trident_player(RuleContext& ctx, contracts::PlayerKey victim,
                                      const Entity& spear, contracts::Vec3 impact);
} // namespace circuit::gameplay::detail
