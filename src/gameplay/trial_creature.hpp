// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "trial_rules.hpp"

namespace circuit::gameplay::detail::trial_rules {

[[nodiscard]] bool nearby_player(RuleContext&, BlockPos, const Presence&, int radius);
[[nodiscard]] bool release_mob(RuleContext&, BlockPos, Spawner&, const Config&, bool ominous);
// Rolls the equipment table of a candidate for a body it fits.
[[nodiscard]] bool gear(RuleContext&, Entity&, const Spawn&);
void prune(RuleContext&, BlockPos, Spawner&, const Config&);
[[nodiscard]] std::vector<BlockPos> trial_targets(RuleContext&, BlockPos, const Spawner&);
void remove_pack(RuleContext&, BlockPos, Spawner&);

} // namespace circuit::gameplay::detail::trial_rules
