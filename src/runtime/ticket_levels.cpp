// SPDX-License-Identifier: AGPL-3.0-only
#include "ticket_levels.hpp"
#include <algorithm>
#include <iterator>
#include <tuple>
#include <vector>

namespace circuit::runtime::detail {
namespace {
using contracts::ChunkPos;
using gameplay::Ticket;

// The ticket set has one entry per global id. Lists are already sorted by
// that id, so a changed footprint under a reused id compares unequal in the
// merge. Renewing only the lifetime has no effect on either level.
auto footprint(const Ticket& t) {
    return std::tuple{t.id, t.dimension, t.center, t.radius, t.level, t.loads(), t.simulates()};
}

void include(ColumnLevels& affected, const Ticket& t) {
    if (t.level >= contracts::unloaded_level) return;
    const auto r = t.reach();
    for (auto x = t.center.x - r; x <= t.center.x + r; ++x)
        for (auto z = t.center.z - r; z <= t.center.z + r; ++z)
            affected.try_emplace(ChunkPos{x, z});
}

// Intersect each surviving ticket with the affected rows. The two minima
// are independent until all contributors have been considered.
void apply(ColumnLevels& affected, const Ticket& t) {
    if (t.level >= contracts::unloaded_level) return;
    const auto r = t.reach();
    const auto first = std::max(t.center.x - r, affected.begin()->first.x);
    const auto last = std::min(t.center.x + r, affected.rbegin()->first.x);
    for (auto x = first; x <= last; ++x) {
        auto it = affected.lower_bound({x, t.center.z - r});
        while (it != affected.end() && it->first.x == x && it->first.z <= t.center.z + r) {
            const auto distance = contracts::chebyshev_distance(it->first, t.center);
            const auto value = static_cast<std::uint8_t>(t.level + std::max(0, distance - t.radius));
            if (t.loads()) it->second.load = std::min(it->second.load, value);
            if (t.simulates()) it->second.simulation = std::min(it->second.simulation, value);
            ++it;
        }
    }
}
} // namespace

ColumnLevels affected_levels(contracts::DimensionId dimension, std::span<const Ticket> before,
                             std::span<const Ticket> after, const ColumnLevels* restored,
                             std::span<const ChunkPos> expiring) {
    ColumnLevels affected;
    if (restored) {
        // A checkpoint can contain columns from before its tickets changed.
        for (const auto& [pos, levels] : *restored) affected.try_emplace(pos);
        for (const auto& t : after)
            if (t.dimension == dimension) include(affected, t);
    } else {
        std::vector<Ticket> changed;
        std::ranges::set_symmetric_difference(before, after, std::back_inserter(changed), {}, footprint, footprint);
        for (const auto& t : changed)
            if (t.dimension == dimension) include(affected, t);
    }
    // A pearl or portal can cover a temporary border after the regular
    // chunk stage. Its ticket is then already in both lists.
    for (auto pos : expiring) affected.try_emplace(pos);
    if (affected.empty()) return affected;
    for (const auto& t : after)
        if (t.dimension == dimension) apply(affected, t);
    for (auto& [pos, levels] : affected)
        levels.simulation = std::max(levels.simulation, levels.load);
    return affected;
}

} // namespace circuit::runtime::detail
