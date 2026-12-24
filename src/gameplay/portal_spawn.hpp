// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// The random tick of a Nether portal block in the Overworld. Its caller has
// already matched the block (random_ticks). Outside the rule set with
// portals this does nothing and draws nothing.
void portal_random_tick(RuleContext& ctx, contracts::BlockPos at);

} // namespace circuit::gameplay::detail
