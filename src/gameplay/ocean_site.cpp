// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/structure_program.hpp>
#include <algorithm>

namespace circuit::gameplay {
std::optional<contracts::BlockPos> StructureProgram::eye_site(
        contracts::BlockPos at, const std::function<const ColumnStructures*(ChunkPos)>& saved) const {
    // Both bundled eye_of_ender_located tags contain just the stronghold.
    // Test ring candidates in distance order. A saved empty start rules
    // out prediction, including for a column that is currently suspended.
    constexpr std::string_view name = "minecraft:stronghold";
    struct Candidate {
        std::int64_t distance;
        ChunkPos column;
        contracts::BlockPos point;
    };
    std::vector<Candidate> order;
    const auto& plan = layout();
    const auto sets = plan.sets();
    for (std::size_t i = 0; i < sets.size(); ++i) {
        const auto& set = sets[i];
        if (!set.active || set.pattern != StructureSet::Pattern::concentric ||
            std::ranges::none_of(set.members,[&](const auto& m){return m.name == name;})) continue;
        for (auto col : plan.ring_positions(i)) {
            const auto point = set.locate(col);
            if (!contracts::within_border(point)) continue;
            const auto x = std::int64_t{point.x}-at.x, z = std::int64_t{point.z}-at.z;
            order.push_back({x*x+z*z,col,point});
        }
    }
    std::ranges::stable_sort(order,{},&Candidate::distance);
    for (const auto& c : order) {
        if (const auto* column = saved(c.column)) {
            const auto* known = column->start(name);
            if (known && known->valid()) return c.point;
        } else {
            const auto predicted = predict(c.column);
            if (predicted && std::ranges::find(*predicted,name) != predicted->end()) return c.point;
        }
    }
    return {};
}

std::optional<contracts::BlockPos> StructureProgram::dolphin_site(
        contracts::BlockPos at, const std::function<const ColumnStructures*(ChunkPos)>& saved) const {
    // Only the two ocean-ruin and two shipwreck variants belong to the
    // dolphin_located tag in either release. A stored empty column wins.
    const auto wanted = [](std::string_view name) {
        return name == "minecraft:ocean_ruin_cold" || name == "minecraft:ocean_ruin_warm" ||
               name == "minecraft:shipwreck" || name == "minecraft:shipwreck_beached";
    };
    constexpr int range = 50;
    const auto cell = contracts::chunk_of(at);
    std::optional<contracts::BlockPos> result;
    std::int64_t best = INT64_MAX;
    const auto& plan = layout();
    for (const auto& set : plan.sets()) {
        if (!set.active || !set.spacing || set.pattern == StructureSet::Pattern::concentric ||
            !std::ranges::any_of(set.members, [&](const auto& m) { return wanted(m.name); })) continue;
        const int steps = (range + set.spacing - 1) / set.spacing;
        for (int dx = -steps; dx <= steps; ++dx) for (int dz = -steps; dz <= steps; ++dz) {
            const auto col = set.candidate(plan.seed(), {cell.x + dx * set.spacing, cell.z + dz * set.spacing});
            if (!col || std::abs(col->x - cell.x) > range || std::abs(col->z - cell.z) > range) continue;
            const auto point = set.locate(*col);
            if (!contracts::within_border(point)) continue;
            const auto x = std::int64_t{point.x} - at.x, z = std::int64_t{point.z} - at.z;
            const auto distance = x*x + z*z;
            if (distance >= best) continue;
            const auto* known = saved(*col);
            bool valid{};
            if (known) {
                for (const auto& m : set.members) {
                    if (!wanted(m.name)) continue;
                    const auto* start = known->start(m.name);
                    if (start && start->valid()) valid = true;
                }
            } else {
                const auto names = predict(*col);
                if (!names) continue;
                valid = std::ranges::any_of(set.members, [&](const auto& m) {
                    return wanted(m.name) && std::ranges::find(*names, m.name) != names->end();
                });
            }
            if (valid) {
                result = point;
                best = distance;
            }
        }
    }
    return result;
}
} // namespace circuit::gameplay
