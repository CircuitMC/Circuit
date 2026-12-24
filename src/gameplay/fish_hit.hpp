// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "blast_impact.hpp"
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
[[nodiscard]] bool hit_fish(RuleContext&, const Entity& victim, const Entity& projectile,
                            contracts::PlayerKey owner, contracts::Vec3 impact, float amount, BlastImpact blast = {});
void expose_fish(RuleContext&, EntityId, contracts::TraceKind, float points, std::uint32_t source = 0);
} // namespace circuit::gameplay::detail
