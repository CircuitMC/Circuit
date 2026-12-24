// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <circuit/gameplay/game_data.hpp>

namespace circuit::gameplay::detail {
[[nodiscard]] std::optional<GameData::Fireworks> rocket_payload(const RuleContext& ctx, const ItemStack& item);
[[nodiscard]] Entity make_rocket(contracts::PlayerKey owner, contracts::Vec3 at, contracts::Vec3 velocity, bool angled,
                                 const ItemStack& stack, GameData::Fireworks stars, LevelRandom& random);
[[nodiscard]] contracts::Result<std::function<void()>> plan_rocket(RuleContext&, const contracts::PlayerUse&);
[[nodiscard]] contracts::Result<std::function<void()>> plan_boost(RuleContext&, const contracts::PlayerBoost&);
[[nodiscard]] Vec3 carry_rocket(RuleContext&, Entity&);
bool dispense_rocket(RuleContext&, BlockPos, Direction, const ItemStack&);
void explode_firework(RuleContext&, const Entity& rocket);
void hit_player_firework(RuleContext&, contracts::PlayerKey, const Entity&, float);
} // namespace circuit::gameplay::detail
