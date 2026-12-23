// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/ids.hpp>
#include <circuit/gameplay/vibration.hpp>

namespace circuit::gameplay::detail {

// The warning check precedes the player's warning increment. A failed
// emergence keeps the shrieker's existing fallback and consumes no id.
[[nodiscard]] bool warden_nearby(RuleContext&, contracts::BlockPos origin);
[[nodiscard]] bool try_summon_warden(RuleContext&, contracts::BlockPos origin);
void warden_vibration(RuleContext&, const vibration::Signal&);

} // namespace circuit::gameplay::detail
