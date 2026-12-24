// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::woodland {
bool family(EntityKind);
bool still(const Entity&);
void advance(RuleContext&, EntityId);
void upset(RuleContext&, Entity&, contracts::PlayerKey, bool player);
std::optional<contracts::Vec3> goal(RuleContext&, Entity&);
bool nursery(RuleContext&, Entity&);
bool ripe(BlockState, bool berry);
int harvest(RuleContext&, contracts::BlockPos, bool berry);
} // namespace circuit::gameplay::detail::woodland
