// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::equipped {
[[nodiscard]] Entity offspring(const Entity& parent, const Entity& mate, LevelRandom&, bool legacy);
void prepare(RuleContext&, Entity&);
void advance(RuleContext&, Entity&);
[[nodiscard]] bool convert(RuleContext&, Entity&);
} // namespace circuit::gameplay::detail::equipped
