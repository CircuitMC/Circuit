// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/loot.hpp>
#include <functional>

namespace circuit::gameplay::detail {
// Inputs to a command roll remain live until the stores have been checked.
struct MineRoll {
    const loot::Table* table{};
    LevelRandom level;
    std::optional<RandomSequence> named{};
};
std::optional<std::vector<contracts::ItemStack>> preview_mine(RuleContext&, const contracts::LootGrant::Mine&, MineRoll&);

struct LootPlan {
    std::size_t work{};
    std::uint32_t count{};
    contracts::ItemStack single{};
    std::function<void()> apply{};
};
contracts::Result<LootPlan> prepare_loot(RuleContext&, const contracts::LootGrant&,
                                         std::optional<contracts::BlockPos> origin, std::size_t budget);
contracts::Result<std::function<void()>> plan_loot_grant(RuleContext&, const contracts::LootGrant&);
} // namespace circuit::gameplay::detail
