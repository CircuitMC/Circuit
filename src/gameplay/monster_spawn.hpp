// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/context.hpp>

namespace circuit::gameplay::spawning {

// The light solver sees the previous tick's blocks and one column
// around the queried column. A missing sample reads as zero. Wait for
// a stable neighborhood so a load cannot create artificial darkness.
template <class Previous, class Current>
[[nodiscard]] bool has_spawn_light(ChunkPos pos, Previous previous, Current current) {
    if (!previous(pos)) return false;
    for (int dx = -1; dx <= 1; ++dx)
        for (int dz = -1; dz <= 1; ++dz) {
            if (!dx && !dz) continue;
            const ChunkPos near{pos.x + dx, pos.z + dz};
            if (previous(near) != current(near)) return false;
        }
    return true;
}

// Select the trader encounter on the overworld clock, independently
// of difficulty, block light, and the ambient monster cap.
bool trader_due(TraderSchedule&);
void trade_caravan(RuleContext&, TraderSchedule&, std::span<const ChunkPos> ticking, std::uint64_t seed);

// Once per tick of the overworld: whether this night has a zombie siege. It
// does not need a player there; peaceful difficulty and daylight cancel it.
void decide_siege(RuleContext&, SiegeState&, std::uint64_t seed);

// The world decision is checked before collecting any candidates.
// The caller passes only player-near, fully resumed ticking chunks.
void spawn_monsters(RuleContext&, BlockPos spawn, std::int32_t sea_level, const Weather&,
                    std::vector<ChunkPos> ticking, std::uint64_t seed = 0,
                    std::uint16_t* patrol_delay = nullptr, std::uint16_t* insomnia_delay = nullptr,
                    SiegeState* siege = nullptr);

// Whether a called zombie, husk, zombie villager or zombified piglin can appear
// at the low corner of this cell, free of blocks, bodies and players near it.
[[nodiscard]] bool reinforcement_site(RuleContext&, EntityKind, BlockPos);

} // namespace circuit::gameplay::spawning
