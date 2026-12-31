// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "mob_loot.hpp"
#include <circuit/gameplay/reward_loot.hpp>

namespace circuit::gameplay::detail::mob_loot {

// Keep a shearing or gift roll private until all of its entities fit.
struct Reward {
    Rolled drops;
    std::optional<LevelRandom> level;
    void publish(RuleContext&) const;
};

[[nodiscard]] const RewardTable* reward_table(const RuleContext&, std::string_view name);
[[nodiscard]] std::optional<Reward> reward(RuleContext&, const Entity&, const RewardTable&,
                                           const contracts::ItemStack* tool = nullptr);

} // namespace circuit::gameplay::detail::mob_loot
