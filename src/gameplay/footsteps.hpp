// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::footsteps {
void player_step(RuleContext&, PlayerInventory&, PlayerAvatar&);
void mob_step(RuleContext&, contracts::EntityId);
[[nodiscard]] float speed_bonus(const RuleContext&, const Entity&);
} // namespace circuit::gameplay::detail::footsteps
