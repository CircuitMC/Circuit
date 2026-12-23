// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::armor_reply {
void on_melee(RuleContext&, const Entity& wearer, contracts::PlayerKey attacker, bool smash);
void on_player(RuleContext&, PlayerInventory&, EntityId attacker);
void damage(RuleContext&, const Entity& wearer, contracts::PlayerKey attacker, float amount);
} // namespace circuit::gameplay::detail::armor_reply
