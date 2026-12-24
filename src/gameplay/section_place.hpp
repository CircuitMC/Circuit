// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "player_section.hpp"
#include <circuit/contracts/ids.hpp>

namespace circuit::gameplay::detail {

// A body that changes its section goes behind the others of the new one.
// `turn` counts the changes of the running tick.
inline void change_section(Entity& e, contracts::Vec3 to, std::uint64_t next_id, contracts::Tick now, std::uint32_t& turn) {
    const auto a = contracts::block_of(e.position), b = contracts::block_of(to);
    if (a.x >> 4 == b.x >> 4 && a.y >> 4 == b.y >> 4 && a.z >> 4 == b.z >> 4) return;
    e.place = {next_id - 1, now, turn++};
}

// Recorded on both official servers: a column is saved, and comes back,
// section by section, those below zero last. An entity that never changed
// its section stands where it joined, which its id tells.
inline auto saved_rank(const Entity& e) {
    return std::tuple{player_section(e.position), e.place.moved() ? e.place.last : e.id.value, e.place.tick, e.place.turn};
}

} // namespace circuit::gameplay::detail
