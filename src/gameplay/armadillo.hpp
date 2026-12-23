// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::armadillos {
void advance(RuleContext&, Entity&);
bool curled(const Entity&);
void startle(Entity&);
void extinguish_alarm(Entity&);
} // namespace circuit::gameplay::detail::armadillos
