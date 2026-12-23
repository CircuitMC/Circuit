// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/contact_position.hpp>

namespace circuit::contracts::cauldron_event {

enum class Action : std::uint8_t {
    player_lava = 1, player_extinguished = 2, item_destroyed = 3,
    neutral_extinguished = 4, hostile_extinguished = 5, creature_ignited = 6,
    // An immersion in water or powder snow, independent of any cauldron.
    neutral_immersed = 7, hostile_immersed = 8,
    // A strike after a creature has ticked. a is the body and b the bolt.
    creature_struck = 9
};

[[nodiscard]] inline std::uint64_t payload(Action action, Vec3 origin) noexcept {
    if (action < Action::player_lava || action > Action::creature_struck) return 0;
    return contact_position::encode(static_cast<std::uint8_t>(action), origin);
}

[[nodiscard]] constexpr Action action(const TraceRecord& e) noexcept {
    if (e.kind != TraceKind::cauldron_contact || !contact_position::valid(e)) return {};
    const auto value = static_cast<Action>(e.c & 255);
    if (value == Action::creature_struck)
        return e.a && e.b && e.a != e.b && e.key.phase == Phase::entities && e.key.root == e.b ? value : Action{};
    if (value > Action::creature_ignited && (!e.a || e.b)) return {};
    return value >= Action::player_lava && value <= Action::hostile_immersed ? value : Action{};
}

using contact_position::origin;

} // namespace circuit::contracts::cauldron_event
