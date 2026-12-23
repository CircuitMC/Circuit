// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "internal.hpp"
#include <circuit/gameplay/player.hpp>

namespace circuit::gameplay::detail {
bool spin_attack(RuleContext&, PlayerInventory&, const physics::Aabb&, contracts::Vec3 origin, bool landed, std::uint64_t admission);
void spin_step(RuleContext&, PlayerInventory&, const player::TickState&, std::uint64_t admission);
[[nodiscard]] contracts::Result<std::function<void()>> plan_spin_tick(
    RuleContext&, contracts::PlayerKey, const AvatarPoses*, std::uint64_t admission);
[[nodiscard]] contracts::Result<std::function<void()>> plan_trident(
    RuleContext&, const contracts::PlayerTrident&, const AvatarPoses*);
}
