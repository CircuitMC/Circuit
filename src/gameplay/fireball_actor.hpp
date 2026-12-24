// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::detail {

// The travelling entity stores a UUID. Resolve a running id only at
// release, while separating from the shooter or at an actual contact.
struct FireballActor {
    contracts::PlayerKey player{};
    EntityId mob{};
    [[nodiscard]] bool living() const noexcept { return player != contracts::PlayerKey{} || mob.value; }
};

[[nodiscard]] FireballActor fireball_actor(RuleContext&, entity::Uuid, contracts::Vec3 center);
[[nodiscard]] bool direct_fireball_hit(RuleContext&, const Entity&, contracts::EntityId target, contracts::Vec3 at,
                                         contracts::PlayerKey owner);
void direct_fireball_hit(RuleContext&, const Entity&, contracts::PlayerKey target, contracts::Vec3 at,
                         FireballActor owner);
void detonate_fireball(RuleContext&, const Entity&, contracts::PlayerKey owner);
void record_fireball_source(RuleContext&, const Entity&, contracts::Vec3 impact, bool blast = false);

} // namespace circuit::gameplay::detail
