// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/world_codec.hpp"
#include <circuit/contracts/trace.hpp>
#include <map>
#include <span>
#include <stdexcept>
#include <utility>

namespace circuit::view::ignition {
using Position = std::pair<contracts::DimensionId, contracts::BlockPos>;
struct Groups {
    struct Write {
        std::size_t root;
        std::uint64_t state;
        std::uint32_t first;
        bool opening;
        bool reopened{};
    };
    std::map<Position, Write> writes;
};

inline bool level_effect(const contracts::TraceRecord& e) {
    return e.kind == contracts::TraceKind::level_event && ((e.a == 2001 && e.c != 2 && e.c != 3) || e.a == 1503 || e.a == 1038);
}

// The halves of a door that falls to a creature. Their breaks follow its last crack.
inline bool fallen_door(std::span<const contracts::TraceRecord> events, std::size_t i) {
    const auto& key = events[i].key;
    while (i-- && events[i].key.phase == key.phase && events[i].key.root == key.root)
        if (events[i].kind == contracts::TraceKind::door_crack) return events[i].b == 11;
    return false;
}

inline bool sound(const contracts::TraceRecord& e) {
    if (e.kind != contracts::TraceKind::sound_played || e.key.phase != contracts::Phase::commands) return false;
    const auto kind = static_cast<contracts::SoundEvent>(e.a & 255);
    return kind == contracts::SoundEvent::flint_and_steel_use || kind == contracts::SoundEvent::fire_charge_use;
}

inline int destroyed(const server::BlockPalette& palette, std::uint64_t previous) {
    // The level has already changed. Translate the state recorded
    // before destruction. The current cell may already be air.
    // The upper half of a door that falls to a zombie is told as air (creatures/doors).
    if (!previous) return 0;
    if (previous > UINT32_MAX) throw std::logic_error("bad destroyed block state");
    const auto state = gameplay::BlockState::decode(static_cast<std::uint32_t>(previous));
    if (!state) throw std::logic_error("bad destroyed block state");
    const auto data = palette.wire(*state);
    if (data <= 0) throw std::logic_error("unmapped destroyed block state");
    return data;
}
} // namespace circuit::view::ignition
