// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/block.hpp>
#include <cstdint>
#include <optional>

namespace circuit::gameplay {
class RuleContext;
namespace bulb {
[[nodiscard]] bool present(BlockState state);
[[nodiscard]] std::optional<std::uint8_t> signal(BlockState state);
[[nodiscard]] bool rising(BlockState before, BlockState after, bool lit);
void update(RuleContext& ctx, contracts::BlockPos pos, BlockState state);
} // namespace bulb
} // namespace circuit::gameplay
