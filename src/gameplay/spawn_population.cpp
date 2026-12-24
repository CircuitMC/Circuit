// SPDX-License-Identifier: AGPL-3.0-only
#include "spawn_population.hpp"
#include <circuit/gameplay/context.hpp>
#include <algorithm>
#include <cmath>
#include <optional>

namespace circuit::gameplay::spawning {

void Potential::add(BlockPos cell, double charge) {
    if (charge > 0.) sources_.push_back({cell, charge});
}

bool Potential::permits(BlockPos cell, const BiomePopulation::Cost& cost) const {
    if (cost.charge == 0.) return true;
    double strength{};
    for (const auto& point : sources_) {
        const double x = static_cast<double>(point.cell.x) - cell.x;
        const double y = static_cast<double>(point.cell.y) - cell.y;
        const double z = static_cast<double>(point.cell.z) - cell.z;
        const auto squared = x * x + y * y + z * z;
        if (squared == 0.) return false;
        strength += point.charge / std::sqrt(squared);
    }
    return strength * cost.charge <= cost.budget;
}

void Potential::observe(RuleContext& ctx, const Entity& body) {
    if (!ctx.has_spawn_costs()) return;
    const auto cell = contracts::block_of(body.position);
    const auto* table = ctx.biome_population(ctx.biome_at(cell));
    if (const auto* cost = table ? table->cost(body.kind) : nullptr) add(cell, cost->charge);
}

bool Potential::reserve(BlockPos cell, EntityKind kind, const BiomePopulation* table) {
    const auto* cost = table ? table->cost(kind) : nullptr;
    if (!cost) return true;
    if (!permits(cell, *cost)) return false;
    add(cell, cost->charge);
    return true;
}

const BiomePopulation::Group* choose(RuleContext& ctx, const BiomePopulation::Pool& pool) {
    return pool.total > 0 ? pool.draw(ctx.random_int(pool.total)) : nullptr;
}

int group_attempts(RuleContext& ctx, const BiomePopulation::Group& group) {
    if (group.minimum == group.maximum) return group.minimum;
    return group.minimum + ctx.random_int(group.maximum - group.minimum + 1);
}

std::size_t population_limit(std::span<const Presence> players, std::size_t per_player) {
    constexpr int radius = 8;
    constexpr int diameter = 2 * radius + 1;
    std::vector<ChunkPos> centers;
    std::optional<ChunkPos> first;
    for (const auto& p : players) {
        if (p.spectator || !contracts::within_border(p.position)) continue;
        const auto pos = contracts::chunk_of(contracts::block_of({p.position.x, 0., p.position.z}));
        if (!first) first = pos;
        else if (pos != *first) {
            if (centers.empty()) centers.reserve(players.size());
            centers.push_back(pos);
        }
    }
    if (centers.empty()) return first ? per_player : 0;
    centers.push_back(*first);
    std::ranges::sort(centers);
    centers.erase(std::ranges::unique(centers).begin(), centers.end());

    // Each square contributes one interval of length 17 to each row.
    // Equal lengths put both ends in order, so only the immediately
    // preceding interval can extend the covered prefix of the next one.
    std::vector<ChunkPos> rows;
    rows.reserve(centers.size() * diameter);
    for (const auto c : centers)
        for (int x = -radius; x <= radius; ++x) rows.push_back({c.x + x, c.z});
    std::ranges::sort(rows);
    std::size_t area = diameter;
    for (std::size_t i = 1; i < rows.size(); ++i)
        area += rows[i].x == rows[i - 1].x ? std::min(diameter, rows[i].z - rows[i - 1].z) : diameter;
    return area * per_player / (diameter * diameter);
}

bool natural_range(const RuleContext& ctx, std::span<const Presence> players, BlockPos spawn, Vec3 feet) {
    return natural_range(players, spawn, feet) && ctx.border().contains(contracts::block_of(feet));
}
bool natural_range(std::span<const Presence> players, BlockPos spawn, Vec3 feet) {
    if (!contracts::within_border(feet) || !contracts::within_border(spawn)) return false;
    const auto dx = feet.x - (spawn.x + .5), dy = feet.y - (spawn.y + .5), dz = feet.z - (spawn.z + .5);
    return dx * dx + dy * dy + dz * dz >= 24 * 24 &&
           !nearest_player(players, feet, 24) && nearest_player(players, feet, 128).has_value();
}

} // namespace circuit::gameplay::spawning
