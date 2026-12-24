// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::village {
[[nodiscard]] bool cure(RuleContext&, Entity&);
// After a blow of a zombie: half of the villagers it kills turn on normal
// difficulty and every one on hard.
void infect(RuleContext&, EntityId);
[[nodiscard]] std::optional<contracts::Vec3> turn(RuleContext&, Entity&);
void attacked(Entity&, contracts::PlayerKey);
void witnesses(RuleContext&, const Entity&, contracts::PlayerKey);
void protect(RuleContext&, Entity&);
} // namespace circuit::gameplay::detail::village
