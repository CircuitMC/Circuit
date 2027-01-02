// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/animal_contact.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/damage.hpp>
#include <string_view>
#include <functional>
#include <circuit/gameplay/physics.hpp>
#include <optional>

namespace circuit::gameplay::animal {
struct WeaponBonus {
    damage::Change extra{};
    float knockback{}, ignite{}, density{};
    damage::Change armor_adjustment{};
    std::uint8_t bane{};
    float wind_radius{}, wind_strength{};
    bool reflected{};
};

[[nodiscard]] WeaponBonus mob_bonus(const GameData*, const Entity&, std::string_view victim);
[[nodiscard]] WeaponBonus melee_bonus(const GameData*, const PlayerInventory&, std::string_view victim,
                                      std::string_view damage_type = "minecraft:player_attack");

// Resolve one strike and any secondary targets as a single command.
// The result indicates whether to charge the attacking player's tool.
struct Melee {
    float amount, charged;
    std::uint64_t flags;
    std::optional<contracts::Vec3> origin{};
    WeaponBonus bonus{};
    double sweep_ratio{};
    float charge{1};
};
// Prepare all mob contacts before publishing a player hit. A shield,
// immunity or failed preflight discards the plan without consuming drops.
using SweepCommit = std::move_only_function<void()>;
[[nodiscard]] contracts::Result<SweepCommit> sweep_mobs(RuleContext&, const PlayerInventory&,
                                                        const physics::Aabb&, std::uint64_t admission, Melee);
[[nodiscard]] contracts::Result<bool> strike_animals(RuleContext&, const PlayerInventory&, const Entity& target,
                                                      std::uint64_t admission, Melee);

} // namespace circuit::gameplay::animal
