// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/reward_loot.hpp>

namespace circuit::gameplay::detail {
// Ids are provisional until the enclosing action is known to commit.
class LootCharts {
public:
    void bind(RewardContext&, RuleContext&, BlockPos, std::size_t prior = 0);
    // The stacks of a sealed inventory. Without a seed of its own it draws
    // from the sequence of its table, which advances in publish(). `after`
    // is the state of that sequence once earlier parts of the action ran.
    [[nodiscard]] std::vector<contracts::ItemStack> open(RuleContext&, const DeferredLoot&, std::size_t capacity,
                                                         const RewardContext&, const RandomSequence* after = nullptr);
    void publish(RuleContext&) const;
    [[nodiscard]] std::size_t count() const noexcept { return sites_.size(); }
private:
    struct Shared {
        std::string key;
        SequenceIdHash hash;
        RewardRandom next;
    };
    std::vector<std::pair<std::int32_t, BlockPos>> sites_;
    std::optional<Shared> shared_;
};
// Paint an undiscovered survey map without ticking or loading columns.
void outline_chart(RuleContext& ctx, MapData& map);
[[nodiscard]] std::optional<contracts::ComponentPatch> explorer_chart(RuleContext&, BlockPos,
                                                                       std::string_view symbol);
} // namespace circuit::gameplay::detail
