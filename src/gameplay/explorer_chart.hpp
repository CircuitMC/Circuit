// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/reward_loot.hpp>

namespace circuit::gameplay::detail {
// Ids are provisional until the enclosing action is known to commit.
class LootCharts {
public:
    void bind(RewardContext&, RuleContext&, BlockPos, std::size_t prior = 0);
    void publish(RuleContext&) const;
    [[nodiscard]] std::size_t count() const noexcept { return sites_.size(); }
private:
    std::vector<std::pair<std::int32_t, BlockPos>> sites_;
};
// Paint an undiscovered survey map without ticking or loading columns.
void outline_chart(RuleContext& ctx, MapData& map);
[[nodiscard]] std::optional<contracts::ComponentPatch> explorer_chart(RuleContext&, BlockPos,
                                                                       std::string_view symbol);
} // namespace circuit::gameplay::detail
