// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail::care {
using Plan = contracts::Result<std::function<void()>>;
[[nodiscard]] bool food_for(EntityKind, std::uint16_t item, bool modern);
[[nodiscard]] bool ready(const Entity&);
[[nodiscard]] bool mature(RuleContext&, contracts::EntityId);
[[nodiscard]] std::optional<contracts::Vec3> site(RuleContext&, Entity&);
[[nodiscard]] Plan interact(RuleContext&, const contracts::PlayerUseAnimal&, const Entity&, std::uint8_t slot,
                            const contracts::ItemStack&, bool creative, contracts::Vec3 eye, std::uint64_t admission);
[[nodiscard]] std::optional<Plan> products(RuleContext&, const contracts::PlayerUseAnimal&, const Entity&,
                                           std::uint8_t, const contracts::ItemStack&, bool, contracts::Vec3, std::uint64_t);
} // namespace circuit::gameplay::detail::care
