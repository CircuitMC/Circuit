// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
// Only called for an active column during an Overworld thunderstorm.
void try_lightning(RuleContext& ctx, ChunkPos chunk);
bool lightning_rod(BlockState state);
} // namespace circuit::gameplay::detail
