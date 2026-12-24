// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <string_view>

namespace circuit::gameplay::detail {

[[nodiscard]] std::string_view witch_potion(WitchDrink) noexcept;
[[nodiscard]] constexpr std::string_view remedy(float health) {
    return health <= 4.f ? "minecraft:healing" : "minecraft:regeneration";
}
// The caster may move in storage when this appends a projectile.
void witch_turn(RuleContext&, Entity&, std::optional<contracts::Vec3> golem);

} // namespace circuit::gameplay::detail
