// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/game_data.hpp>

namespace circuit::server {

// Color shared by tipped arrow metadata and splash potion break events.
[[nodiscard]] std::optional<std::int32_t> mixed_potion_color(const gameplay::GameData::ItemEffects& effects);

} // namespace circuit::server
