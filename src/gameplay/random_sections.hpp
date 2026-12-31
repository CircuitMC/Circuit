// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
// Lightning and precipitation precede section selection. The returned
// speed is the number of picks in each eligible section of this column.
[[nodiscard]] std::int32_t begin_random_ticks(RuleContext& ctx, ChunkPos chunk);
void tick_random_section(RuleContext& ctx, ChunkPos chunk, std::int32_t section, std::int32_t speed);
} // namespace circuit::gameplay::detail
