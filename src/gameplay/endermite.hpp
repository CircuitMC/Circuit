// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "blast_impact.hpp"
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {
// HurtTime read from a region is a visual clock. A new hit starts
// a full native protection window and supersedes the old display.
inline void begin_endermite_hurt(EndermitePayload& m) noexcept {
    m.traits.restored_hurt = 0;
    m.hurt_time = 10;
}
void run_endermite(RuleContext&, EntityId, Entity&);
// Zero points for a thrown contact. Rejected arrows bounce.
bool hit_endermite(RuleContext&, const Entity& victim, const Entity& projectile,
                   contracts::PlayerKey owner, contracts::Vec3 impact, float damage, BlastImpact blast = {});
} // namespace circuit::gameplay::detail
