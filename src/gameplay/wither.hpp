// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::wither {

[[nodiscard]] bool can_break(BlockState);
void advance(RuleContext&, Entity&);
[[nodiscard]] std::optional<contracts::Vec3> attack(RuleContext&, Entity&);
void steer(Entity&, contracts::Vec3&, std::optional<contracts::Vec3> target = {});

} // namespace circuit::gameplay::detail::wither
