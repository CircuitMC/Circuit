// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>
#include <circuit/gameplay/level_random.hpp>

namespace circuit::gameplay::detail {

[[nodiscard]] bool enchant_fishing_loot(const GameData&, LevelRandom&, contracts::ItemStack&, std::int32_t);
[[nodiscard]] std::optional<contracts::ItemStack> fishing_loot(
    const GameData&, LevelRandom&, std::int32_t luck, bool open_water, std::string_view biome);

} // namespace circuit::gameplay::detail
