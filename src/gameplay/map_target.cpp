// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/structure_program.hpp>
#include <algorithm>
#include <cstdlib>

namespace circuit::gameplay {
std::optional<MapTarget> StructureProgram::map_target(contracts::BlockPos at, std::span<const std::string> names, bool unused,
        const std::function<const ColumnStructures*(ChunkPos)>& saved) const {
    if (!contracts::within_border(at) || names.empty()) return {};
    const auto& plan = layout();
    const auto sets = plan.sets();
    const auto wanted = [&](const auto& member) {
        return std::ranges::find(names, member.name) != names.end();
    };
    const auto here = contracts::chunk_of(at);
    std::int64_t nearest = INT64_MAX;
    std::optional<MapTarget> result;
    auto visit = [&](const StructureSet& set, ChunkPos pos) {
        const auto point = set.locate(pos);
        if (!contracts::within_border(point)) return false;
        const auto dx = std::int64_t{point.x} - at.x, dz = std::int64_t{point.z} - at.z;
        const auto distance = dx * dx + dz * dz;
        const auto* known = saved(pos);
        std::vector<std::string> found;
        if (!known) {
            auto placed = predict(pos);
            if (!placed) return false;
            found = std::move(*placed);
        }
        for (const auto& member : set.members) {
            if (!wanted(member)) continue;
            if (known) {
                const auto* entry = known->start(member.name);
                if (!entry || !entry->valid() || (unused && entry->references)) continue;
            } else if (std::ranges::find(found, member.name) == found.end()) continue;
            if (distance < nearest) {
                nearest = distance;
                result = MapTarget{pos, point, member.name};
            }
            return true;
        }
        return false;
    };
    std::vector<const StructureSet*> spread;
    for (std::size_t i = 0; i < sets.size(); ++i) {
        const auto& set = sets[i];
        if (!set.active || !std::ranges::any_of(set.members, wanted)) continue;
        if (set.pattern == StructureSet::Pattern::concentric) {
            plan.nearest_rings(i, at, [&](ChunkPos pos) { return visit(set, pos); });
        } else if (set.spacing) spread.push_back(&set);
    }
    // Spread placement visits only the perimeter of successively larger
    // regions. The first eligible start in each set competes by distance.
    for (int radius = 0; radius <= (unused ? 100 : 50) && !spread.empty(); ++radius) {
        bool matched{};
        for (const auto* entry : spread) {
            bool stop{};
            for (int dx = -radius; dx <= radius && !stop; ++dx) {
                const auto step = std::abs(dx) == radius ? 1 : 2 * radius;
                for (int dz = -radius; dz <= radius; dz += step) {
                    const ChunkPos probe{here.x + dx * entry->spacing, here.z + dz * entry->spacing};
                    const auto pos = entry->candidate(plan.seed(), probe);
                    if (pos && visit(*entry, *pos)) {
                        matched = stop = true;
                        break;
                    }
                }
            }
        }
        if (matched) break;
    }
    return result;
}

bool StructureProgram::claim_pending(const contracts::VersionBundle& bundle, const MapTarget& target,
                                     PendingStructures& pending, std::size_t& bytes) const {
    const auto found = pending.find(target.origin);
    if (bytes > PendingStructureColumn::max_total) return false;
    PendingStructureColumn fresh;
    if (found == pending.end()) {
        if (pending.size() >= PendingStructureColumn::max_columns) return false;
        auto first = initial(target.origin);
        if (!first || first->bytes().size() > PendingStructureColumn::max_total - bytes) return false;
        fresh = std::move(*first);
    }
    const auto& current = found == pending.end() ? fresh : found->second;
    const auto changed = current.structures().claim(bundle, target);
    if (!changed) return false;
    auto stage = current.with_index(bundle, *changed);
    if (!stage || stage->bytes().size() != current.bytes().size()) return false;
    if (found == pending.end()) {
        const auto size = stage->bytes().size();
        pending.emplace(target.origin, std::move(*stage));
        bytes += size;
    } else found->second = std::move(*stage);
    return true;
}
} // namespace circuit::gameplay
