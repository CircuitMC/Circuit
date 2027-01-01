// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// A wounded zombie, husk, zombie villager or zombified piglin can call
// another of its kind on Hard. `attacked`: the wound has a living source.
// Without one it calls only while it has a target. The newcomer goes for the
// player who struck, or else for the target of the caller.
void call_reinforcements(RuleContext&, contracts::EntityId, bool attacked, contracts::PlayerKey by = {});

} // namespace circuit::gameplay::detail
