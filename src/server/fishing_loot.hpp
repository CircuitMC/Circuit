// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::server {

// Resolve a single-roll category table and its single-roll item tables.
// An unsupported modifier or condition disables the whole catch table.
[[nodiscard]] std::vector<gameplay::GameData::FishingPool> fishing_loot(
    const data::DataPacks&, const protocol::ContentTables&, const gameplay::GameData&);

} // namespace circuit::server
