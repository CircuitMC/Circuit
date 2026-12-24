// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/physics.hpp>

namespace circuit::gameplay::detail {

// maxEntityCramming, measured on both official servers with pigs in a pit:
// each tick, a body that meets more others than the rule less one is wounded
// for 6 with a chance of one in four. Zero and less switch it off.
inline constexpr float cramming_wound = 6;
[[nodiscard]] bool crammed(RuleContext&, const physics::Aabb&, contracts::EntityId self, contracts::PlayerKey player, entity::Uuid id);
void cram(RuleContext&, contracts::EntityId);

} // namespace circuit::gameplay::detail
