// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::village {
int provisions(const VillageState&);
void eat(VillageState&);
void share(RuleContext&, Entity& from, const Entity& to);
void collect(RuleContext&, Entity&);
void bake(RuleContext&, Entity&);
std::optional<contracts::Vec3> tend(RuleContext&, Entity&);
} // namespace circuit::gameplay::detail::village
