// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::snowman {
[[nodiscard]] std::optional<contracts::Vec3> attack(RuleContext&, Entity&);
void trail(RuleContext&, EntityId);
} // namespace circuit::gameplay::detail::snowman
