// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/animal.hpp>
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/items.hpp>

namespace circuit::gameplay::detail {

[[nodiscard]] inline bool breeding_food(EntityKind kind, std::uint16_t item) noexcept {
    return (kind == EntityKind::chicken && item == items::wheat_seeds) ||
           (kind == EntityKind::pig && (item == items::carrot || item == items::potato || item == items::beetroot)) ||
           ((kind == EntityKind::cow || kind == EntityKind::sheep) && item == items::wheat);
}

[[nodiscard]] contracts::Vec3 mature_position(RuleContext& ctx, contracts::Vec3 feet, contracts::AnimalSpecies species);
namespace mob_loot { struct Reward; }
[[nodiscard]] std::optional<mob_loot::Reward> plan_eggs(RuleContext&, const Entity&);
void lay_eggs(RuleContext&, contracts::Vec3, std::uint64_t, const mob_loot::Reward&);
} // namespace circuit::gameplay::detail

namespace circuit::gameplay::animal {
[[nodiscard]] std::int32_t renew_egg_timer(std::uint64_t& state) noexcept;
} // namespace circuit::gameplay::animal
