// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail::leads {
using Plan = contracts::Result<std::function<void()>>;

// "No plan" lets the same click continue to normal feeding, mounting
// or item use. A rejected plan consumes the attempted leash action.
[[nodiscard]] std::optional<Plan> use(RuleContext&, const contracts::PlayerUseAnimal&, const Entity&,
                                      std::uint8_t slot, const ItemStack&, bool creative);
[[nodiscard]] Plan knot(RuleContext&, const contracts::PlayerUseAnimal&);
[[nodiscard]] std::optional<Plan> fence(RuleContext&, const contracts::PlayerUse&, BlockState);
[[nodiscard]] bool dispense(RuleContext&, BlockPos, EntityId);
[[nodiscard]] Plan release_for_boost(RuleContext&, contracts::PlayerKey, contracts::Vec3);
void advance(RuleContext&, EntityId);
// Before the holder or the held one leaves the level.
void depart(RuleContext&, EntityId);
void lose(RuleContext&, EntityId, bool drop = true);
// A creature that turns into another one stays on its lead. The families
// that both releases convert with a second lead also drop one.
void carry(const Entity& from, Entity& to);
void duplicate(RuleContext&, contracts::Vec3);
// Whatever a converting creature held does not follow its new identity.
// It lets go in its own next turn, or at once when entities drop nothing.
void let_go(RuleContext&, const Entity& holder);
} // namespace circuit::gameplay::detail::leads
