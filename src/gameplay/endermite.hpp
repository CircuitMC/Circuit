// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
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
                   contracts::PlayerKey owner, contracts::Vec3 impact, int damage);
// The hostile turn checks range and sight. Resolve the live hand and
// armor again here, as another root may have worn either one out.
void endermite_bite(RuleContext&, const Entity& attacker, contracts::PlayerKey victim);
} // namespace circuit::gameplay::detail
