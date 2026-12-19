// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/contact_position.hpp>

namespace circuit::contracts::cauldron_event {

enum class Action : std::uint8_t {
    player_lava = 1, player_extinguished = 2, item_destroyed = 3,
    neutral_extinguished = 4, hostile_extinguished = 5, creature_ignited = 6
};

[[nodiscard]] inline std::uint64_t payload(Action action, Vec3 origin) noexcept {
    if (action < Action::player_lava || action > Action::creature_ignited) return 0;
    return contact_position::encode(static_cast<std::uint8_t>(action), origin);
}

[[nodiscard]] constexpr Action action(const TraceRecord& e) noexcept {
    if (e.kind != TraceKind::cauldron_contact || !contact_position::valid(e)) return {};
    const auto value = static_cast<Action>(e.c & 255);
    return value >= Action::player_lava && value <= Action::creature_ignited ? value : Action{};
}

using contact_position::origin;

} // namespace circuit::contracts::cauldron_event
