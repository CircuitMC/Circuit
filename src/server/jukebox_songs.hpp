// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/game_data.hpp>
#include <circuit/protocol/components.hpp>

namespace circuit::server {

void bind_jukebox_songs(gameplay::GameData&, const data::DataPacks&, const protocol::ComponentCodec&,
                        const protocol::ComponentContext&);

} // namespace circuit::server
