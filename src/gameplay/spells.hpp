// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>
#include <vector>

namespace circuit::gameplay::detail::spells {
struct Tooth {
    contracts::Vec3 foot{};
    float yaw{};
    int delay{};
};
[[nodiscard]] std::vector<Tooth> pattern(contracts::Vec3 origin, contracts::Vec3 target);
void attack(RuleContext&, const Entity& caster, contracts::Vec3 target);
void summon(RuleContext&, Entity& caster);
[[nodiscard]] bool combat(RuleContext&, Entity& caster);
void idle(RuleContext&, Entity& caster);
void tick(RuleContext&, Entity& caster);
}
