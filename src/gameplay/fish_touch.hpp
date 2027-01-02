// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/stance.hpp>
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
// Player contact runs after the player's ordinary effect ticks. It
// shares one ordered scan for pufferfish and slimes. The caller owns death.
void touch_pufferfish(RuleContext&, PlayerInventory&, PlayerAvatar&, player::Stance pose);
} // namespace circuit::gameplay::detail
