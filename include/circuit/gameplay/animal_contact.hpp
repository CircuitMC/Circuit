// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/world_types.hpp>
#include <string_view>

namespace circuit::gameplay {

// Both the session and the simulation check the current record. A later
// player action must still verify hand, pose, reach and the target ID.
[[nodiscard]] inline bool can_contact_animal(const Entity& e, std::string_view rules,
                                             contracts::DimensionId level) noexcept {
    if (e.returns || !e.matches_kind() || !animal_species(e.kind)) return false;
    const auto& p = e.animal();
    if (!e.has_cow_activity()) return p.no_gravity && p.timers.no_ai;
    if (rules != contracts::portal_rules || level != contracts::DimensionId::overworld || p.timers.no_ai)
        return false;
    return p.activity.origin == (p.no_gravity ? animal::CowOrigin::controlled : animal::CowOrigin::born);
}

} // namespace circuit::gameplay
