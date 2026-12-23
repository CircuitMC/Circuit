// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail {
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
