// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/rules.hpp>

namespace circuit::gameplay::detail::sponge {

// A neighbor notification can hydrate a dry sponge. Only a placement
// (including a state change to wet) can start drying in the Nether.
void update(RuleContext&, BlockPos, BlockState, bool placed);
void placement(RuleContext&, BlockPos, contracts::PlayerKey);

} // namespace circuit::gameplay::detail::sponge
