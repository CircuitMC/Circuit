// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::pets {

[[nodiscard]] bool perch(RuleContext&, const Entity&);
void release(RuleContext&, PlayerInventory&);
void warn(RuleContext&, const Entity&, contracts::PlayerKey);
void assist(RuleContext&, const Entity&, contracts::PlayerKey);
void retaliate(Entity&, entity::Uuid);
[[nodiscard]] std::optional<contracts::Vec3> goal(RuleContext&, Entity&);

} // namespace circuit::gameplay::detail::pets
