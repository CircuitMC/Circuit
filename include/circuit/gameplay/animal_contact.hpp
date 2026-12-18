// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/animal_bounds.hpp>
#include <string_view>

namespace circuit::gameplay {

// Both the session and the simulation check the current record. A later
// player action must still verify hand, pose, reach and the target ID.
[[nodiscard]] inline bool can_contact_animal(const Entity& e, std::string_view rules,
                                             contracts::DimensionId level) noexcept {
    if (e.kind == EntityKind::pig && (rules != contracts::portal_rules || level != contracts::DimensionId::overworld))
        return false;
    if (e.returns || !e.matches_kind() || !animal_species(e.kind)) return false;
    const auto& p = e.animal();
    if (p.injury.dead(e.kind)) return false;
    if (!e.has_breeding_activity()) return p.no_gravity && p.timers.no_ai;
    if (rules != contracts::portal_rules || !breeding_host(e.kind, p.activity.origin, level) || p.timers.no_ai)
        return false;
    if (p.no_gravity) return p.activity.origin == animal::BreedOrigin::controlled;
    return p.activity.origin == animal::BreedOrigin::born || p.activity.walking();
}

} // namespace circuit::gameplay
