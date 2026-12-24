// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_ship.hpp"

namespace circuit::server::jigsaw {
[[nodiscard]] std::optional<Assembly> igloo_marker(
    contracts::ChunkPos, const gameplay::StructureSet::Member&, const Root&,
    gameplay::LevelRandom&, const Sites&);
[[nodiscard]] contracts::BlockPos igloo_cell(const Piece&, contracts::BlockPos local);
[[nodiscard]] int igloo_height(const Piece&, const Sites&);
void settle_igloo(Piece&, int y);
} // namespace circuit::server::jigsaw
