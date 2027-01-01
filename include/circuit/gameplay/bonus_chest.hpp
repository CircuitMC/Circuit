// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <cstddef>
#include <string>
#include <vector>

namespace circuit::gameplay {

class RuleContext;
struct GameData;
struct DeferredLoot;
struct RewardRandom;
struct RewardContext;

// Runtime admission requires a complete, supported table for every sealed
// container. Native and Anvil codecs can carry the unopened record independently.
[[nodiscard]] bool has_bonus_loot(const GameData* data) noexcept;
[[nodiscard]] bool can_open_loot(const GameData*, const DeferredLoot&);
[[nodiscard]] bool can_open_vehicle(const GameData*, const DeferredLoot&);

namespace detail {
// A pure draw for command validation. The world and level RNG are untouched.
[[nodiscard]] std::vector<contracts::ItemStack> bonus_contents(const GameData* data, const DeferredLoot& loot,
                                                               std::size_t capacity = 27, const RewardContext* = nullptr);
// Draw and distribute using a single caller-owned stream. The caller
// publishes the advanced stream only after committing the inventory.
[[nodiscard]] std::vector<contracts::ItemStack> reward_contents(const GameData* data, const DeferredLoot& loot,
                                                                std::size_t capacity, RewardRandom& draws,
                                                                const RewardContext* = nullptr);
// The sequence a sealed inventory without a seed draws from, empty for a
// table that uses the level's own stream.
[[nodiscard]] std::string shared_sequence(const GameData* data, const DeferredLoot& loot);
void open_bonus(RuleContext& ctx, contracts::BlockPos pos);
} // namespace detail

} // namespace circuit::gameplay
