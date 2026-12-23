// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::goats {
void advance(RuleContext&, Entity&);
void contact(RuleContext&, EntityId);
std::optional<contracts::Vec3> approach(const Entity&);
bool occupied(const Entity&);
bool launched(const Entity&);
void drive(Entity&, contracts::Vec3&);
} // namespace circuit::gameplay::detail::goats
