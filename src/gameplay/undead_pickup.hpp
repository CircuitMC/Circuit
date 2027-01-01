// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// Whether an undead would put the offered item in this slot for what it has there.
[[nodiscard]] bool prefers_gear(const RuleContext&, EntityKind, unsigned slot, const contracts::ItemStack& offered,
                                const contracts::ItemStack& held);

// One turn of an undead that picks up gear: it takes what it prefers from the items at its feet.
void gather_gear(RuleContext&, EntityId);

} // namespace circuit::gameplay::detail
