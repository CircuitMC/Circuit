// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "functions.hpp"
#include <circuit/gameplay/reward_loot.hpp>

namespace circuit::server {
[[nodiscard]] std::shared_ptr<const gameplay::ItemModifier>
modifier_argument(const CommandSource&, std::string_view);

// An ordinal slot write can log a computed stack. It cannot also advance
// the world's random stream. Leave those programs to a world-side caller.
[[nodiscard]] std::optional<contracts::ItemStack> modify_stack(
    const CommandSource&, const gameplay::ItemModifier&, gameplay::RewardContext, const contracts::ItemStack&);
} // namespace circuit::server
