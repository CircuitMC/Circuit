// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/flower_pot.hpp>
#include <circuit/gameplay/rules.hpp>
#include <functional>

namespace circuit::gameplay::detail {
std::optional<contracts::Result<std::function<void()>>> flower_pot_use(
    RuleContext&, const contracts::PlayerUse&, const PlayerInventory&, BlockState, const AvatarPoses*, std::uint64_t admission);
} // namespace circuit::gameplay::detail
