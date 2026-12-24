// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
// forgiveDeadPlayers: a creature drops its anger at a player who lies dead in
// its dimension (both official servers).
void forgive(RuleContext&, contracts::EntityId);
} // namespace circuit::gameplay::detail
