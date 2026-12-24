// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail::fangs {
void turn(RuleContext&, contracts::EntityId, Entity&);
void hurt(RuleContext&, contracts::PlayerKey target, const Entity&, contracts::EntityId caster, contracts::PlayerKey owner);
}
