// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
// The game rule universalAnger: a neutral creature whose enemy lies dead turns
// its anger on another player, whatever forgiveDeadPlayers says. Runs before
// the creature forgives anybody.
void share_anger(RuleContext&, EntityId);
} // namespace circuit::gameplay::detail
