// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::trader {
void stock(RuleContext&, Entity&);
bool customer(RuleContext&, EntityId);
void advance(RuleContext&, Entity&);
std::optional<contracts::Vec3> goal(RuleContext&, Entity&);
} // namespace circuit::gameplay::detail::trader
