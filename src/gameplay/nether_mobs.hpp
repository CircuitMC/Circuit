// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::nether {
[[nodiscard]] constexpr bool pig(EntityKind k) noexcept {
    return k == EntityKind::piglin || k == EntityKind::piglin_brute;
}
[[nodiscard]] constexpr bool boar(EntityKind k) noexcept {
    return k == EntityKind::hoglin || k == EntityKind::zoglin;
}
[[nodiscard]] constexpr bool fighter(EntityKind k) noexcept { return pig(k) || boar(k); }
[[nodiscard]] constexpr contracts::TraceKind attack(EntityKind k) noexcept {
    using enum contracts::TraceKind;
    return k == EntityKind::hoglin ? hoglin_attack : k == EntityKind::zoglin ? zoglin_attack :
           k == EntityKind::piglin ? piglin_attack : brute_attack;
}
[[nodiscard]] bool hostile(const Entity&, const PlayerInventory&);
[[nodiscard]] bool prey(const Entity&, const Entity&);
[[nodiscard]] std::optional<contracts::Vec3> avoid(RuleContext&, Entity&);
void anger(Entity&, contracts::PlayerKey);
void alarm(RuleContext&, contracts::PlayerKey, contracts::Vec3, bool sight, EntityId hurt = {});
void guard(RuleContext&, contracts::PlayerKey, BlockState, bool opened);
contracts::Vec3 toss(RuleContext&, EntityId, double dx, double dz, double resistance);
void strike_creature(RuleContext&, const Entity&, const Entity&, float amount);
void hunt(Entity&, const Entity&);
void sound(RuleContext&, Entity&, contracts::TraceKind);
void cool(Entity&);
void clear(Entity&);
bool crossbow(RuleContext&, Entity&, contracts::Vec3 feet, double height);
} // namespace circuit::gameplay::detail::nether
