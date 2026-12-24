// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
void move_dragon(RuleContext&, Entity&);
void dragon_contact(RuleContext&, Entity&);
void turn_dragon(Entity&, Vec3 towards);
} // namespace circuit::gameplay::detail
