// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::server {

// Compile the selected table as a whole. An unknown function, condition
// or item disables generation instead of changing a pool's probabilities.
[[nodiscard]] std::vector<gameplay::GameData::BonusPool> bonus_loot(
    const data::DataPacks& packs, const protocol::ContentTables& tables);

} // namespace circuit::server
