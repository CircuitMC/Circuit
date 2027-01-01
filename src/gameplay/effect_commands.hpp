// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <span>
#include <string>

// Effects of pack enchantments that commands carry out. The engines run them
// after the turn or the admission that caused them, in the same tick.
namespace circuit::gameplay::detail::effect_commands {

// One side of an attack, a player or a creature.
struct Actor {
    const PlayerInventory* player{};
    const Entity* body{};
    explicit Actor(const PlayerInventory& p) : player(&p) {}
    explicit Actor(const Entity& e) : body(&e) {}
    [[nodiscard]] std::string uuid() const;
    [[nodiscard]] contracts::Vec3 at() const;
    [[nodiscard]] std::string_view kind() const;
};

// What follows an attack that hurt, on both sides.
void after_attack(RuleContext&, Actor attacker, Actor victim, std::string_view damage_type);
// What the equipment of the players and of these bodies of the current
// dimension does in every tick.
void each_tick(RuleContext&, std::span<const EntityId> bodies);

} // namespace circuit::gameplay::detail::effect_commands
