// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/protocol/components.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::server {

void compile_reward_tables(gameplay::GameData&, const data::DataPacks&, const protocol::ContentTables&,
                           const protocol::ComponentCodec&, const protocol::ComponentContext&);

} // namespace circuit::server
