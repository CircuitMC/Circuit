// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <functional>
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::stand {
[[nodiscard]] contracts::Result<std::function<void()>> exchange(
    RuleContext&, contracts::PlayerKey, const Entity&, std::uint8_t slot, contracts::ItemStack hand, bool creative, float height);
[[nodiscard]] contracts::Result<std::function<void()>> place(RuleContext&, const contracts::PlayerUse&, BlockState clicked);
// In front of a dispenser, whatever is there.
[[nodiscard]] bool dispense(RuleContext&, BlockPos front, Direction facing, const contracts::ItemStack&);
[[nodiscard]] contracts::Result<void> attack(RuleContext&, const Entity&, const PlayerInventory&, std::uint64_t admission);
[[nodiscard]] bool impact(RuleContext&, const Entity&, const Entity& source, bool radial, bool creative);
// By a blast that no entity caused.
[[nodiscard]] bool blasted(RuleContext&, const Entity&);
void burn(RuleContext&, EntityId, contracts::TraceKind, std::uint32_t source);
[[nodiscard]] bool retire(RuleContext&, EntityId);
} // namespace circuit::gameplay::detail::stand
