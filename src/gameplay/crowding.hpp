// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
// The end of a creature's turn: it and every creature in its box push each
// other apart (creatures/crowding).
void press(RuleContext&, contracts::EntityId);
} // namespace circuit::gameplay::detail
