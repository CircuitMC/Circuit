// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "blast_impact.hpp"
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

void prepare_undead(RuleContext&, Entity&);
void run_undead(RuleContext&, EntityId, Entity&);
void expose_zombie(RuleContext&, EntityId, TraceKind, float points, std::uint32_t source);
[[nodiscard]] bool hit_zombie(RuleContext&, const Entity& target, const Entity& projectile,
                              contracts::PlayerKey owner, contracts::Vec3 impact, float amount, BlastImpact blast = {});

} // namespace circuit::gameplay::detail
