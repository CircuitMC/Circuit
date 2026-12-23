// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::arena {
// Evaluate the audience before chunk activation. The fight itself needs
// the resulting columns, including the outer gateway ring.
bool refresh(RuleContext&, TicketSet&);
bool running(const TicketSet&, Tick now);
void advance(RuleContext&);
void placed(RuleContext&);
void broken(RuleContext&, const Entity& crystal, contracts::PlayerKey attacker);
void defeated(RuleContext&, const Entity& dragon);
void place_gateway(RuleContext&, BlockPos center);
void reset_spike(RuleContext&, unsigned index);
void rebuild_explosion(RuleContext&, Vec3 center);
void ritual_explosion(RuleContext&, const Entity& source);
} // namespace circuit::gameplay::detail::arena
