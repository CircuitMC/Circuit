// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/reward_loot.hpp>

namespace circuit::test {
inline auto mine_loot() {
    using contracts::ItemStack;
    using namespace gameplay;
    // The mine's chest carts stay sealed. Restoring them only needs their table.
    struct Freight final : RewardTable {
        std::string key{"minecraft:chests/abandoned_mineshaft"};
        [[nodiscard]] const std::string& sequence() const noexcept override { return key; }
        [[nodiscard]] SequenceIdHash sequence_hash() const noexcept override { return {}; }
        [[nodiscard]] std::optional<std::vector<ItemStack>> roll(const GameData&, RewardRandom&,
                                                                 const RewardContext&) const override {
            return std::vector<ItemStack>{{1, 1}};
        }
    };
    auto rules = std::make_shared<GameData>();
    rules->reward_tables["minecraft:chests/abandoned_mineshaft"] = std::make_shared<Freight>();
    return rules;
}
} // namespace circuit::test
