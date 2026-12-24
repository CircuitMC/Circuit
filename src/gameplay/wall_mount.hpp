// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <circuit/gameplay/physics.hpp>

namespace circuit::gameplay::detail::walls {
void turn(RuleContext&, contracts::EntityId, Entity&);
void removed(RuleContext&, contracts::EntityId);
[[nodiscard]] physics::Aabb bounds(const Entity&) noexcept;
[[nodiscard]] bool can_hang(RuleContext&, const Entity&);
struct Placement { Entity actor; int choices{}; };
[[nodiscard]] std::optional<Placement> placement(RuleContext&, contracts::BlockPos, contracts::Direction,
                                               const contracts::ItemStack&);
void place(RuleContext&, const Placement&);
// A piston moves it: it comes off its wall, unless it is fixed there.
void pushed(RuleContext&, contracts::EntityId);
bool strike(RuleContext&, contracts::EntityId, bool creative, bool explosion = false);
bool use(RuleContext&, contracts::EntityId, contracts::PlayerKey, std::uint8_t slot, bool creative);
int output(RuleContext&, contracts::BlockPos, contracts::Direction);
} // namespace circuit::gameplay::detail::walls
