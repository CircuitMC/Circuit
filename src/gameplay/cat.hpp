// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <functional>

namespace circuit::gameplay::detail {

contracts::Result<std::function<void()>> care_for_cat(RuleContext&, contracts::PlayerKey, const Entity&,
                                                       std::uint8_t slot, const contracts::ItemStack&, bool creative);

[[nodiscard]] bool relocate_companion(RuleContext&, Entity&, contracts::Vec3);
[[nodiscard]] std::optional<contracts::Vec3> cat_turn(RuleContext&, Entity&);
[[nodiscard]] std::optional<contracts::Vec3> avoid_predator(RuleContext&, const Entity&);

} // namespace circuit::gameplay::detail
