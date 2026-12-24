// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_query.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/runtime/engine.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>

namespace circuit::server {
namespace {
// Location and distance are computed from the start chunk, independently
// of the piece box that happens to include the querying position.
contracts::BlockPos start_position(contracts::ChunkPos column, std::string_view name) {
    const int offset = name == "minecraft:buried_treasure" ? 9 : 0;
    return {column.x * 16 + offset, 0, column.z * 16 + offset};
}
} // namespace

std::expected<StructureSearch::Result, std::string> StructureSearch::run(
    const CommandSource& source, contracts::DimensionId level, contracts::BlockPos origin, const std::string& name) {
    if (!requests_ || !contracts::within_border(origin) || !source.sender.allowed || name.empty())
        return std::unexpected("Structure query unavailable.");
    --requests_;
    const bool tag = name.front() == '#';
    const auto* definitions = source.packs ? source.packs->resources("worldgen/structure") : nullptr;
    const auto* members = tag && source.packs ?
        source.packs->tag("worldgen/structure", std::string_view(name).substr(1)) : nullptr;
    if (tag && (!members || members->empty())) return Result{};
    bool recognized = tag || (definitions && definitions->contains(name));
    std::int64_t best = INT64_MAX;
    Result result{name};
    const auto matches = [&](const std::string& key) {
        return tag ? std::ranges::binary_search(*members, key) : key == name;
    };
    const auto record = [&](const std::string& key, contracts::BlockPos point) {
        const auto x = std::int64_t{point.x} - origin.x, z = std::int64_t{point.z} - origin.z;
        const auto square = x * x + z * z;
        if (square >= best) return;
        best = square;
        result.answer = StructureAnswer{tag ? name + " (" + key + ")" : name, point,
            static_cast<std::int32_t>(std::sqrt(static_cast<double>(square)))};
    };

    using Set = gameplay::StructureSet;
    using Pos = contracts::ChunkPos;
    std::set<std::string_view> planned;
    if (const auto* program = source.engine.structure_program(level)) {
        const auto& layout = program->layout();
        const auto sets = layout.sets();
        std::vector<std::size_t> rings, spread;
        std::size_t cost = 1;
        for (std::size_t i = 0; i < sets.size(); ++i) {
            const auto& entry = sets[i];
            if (!entry.active) continue;
            bool wanted = false;
            cost += 1 + entry.members.size() * entry.members.size();
            for (const auto& m : entry.members) {
                if (!matches(m.name)) continue;
                recognized = wanted = true;
                planned.insert(m.name);
            }
            if (wanted) (entry.pattern == Set::Pattern::concentric ? rings : spread).push_back(i);
        }

        const auto visit = [&](std::size_t index, Pos pos) -> std::expected<bool, std::string> {
            const auto& entry = sets[index];
            if (cost > scans_) return std::unexpected("Structure query limit exceeded.");
            scans_ -= cost;
            const auto saved = source.engine.structure_index({level, pos});
            std::optional<std::string> found;
            if (!saved) {
                auto predicted = program->predict_member(pos, index, [&](std::string_view key) { return matches(std::string(key)); });
                if (!predicted) return std::unexpected(predicted.error());
                found = std::move(*predicted);
            }
            for (const auto& member : entry.members) {
                if (!matches(member.name)) continue;
                if (saved) {
                    const auto* start = saved->start(member.name);
                    if (!start || !start->valid()) continue;
                } else if (found != member.name) continue;
                record(member.name, entry.locate(pos));
                return true;
            }
            return false;
        };
        for (const auto i : rings) {
            std::optional<std::string> failure;
            layout.nearest_rings(i, origin, [&](Pos pos) {
                const auto ok = visit(i, pos);
                if (!ok) failure = ok.error();
                return !ok || *ok;
            });
            if (failure) return std::unexpected(std::move(*failure));
        }

        // The first successful ring of spread regions wins. A closer
        // start on the opposite side of the region edge can be outside
        // that ring. The locate offset is independent of the piece pivot.
        const auto here = contracts::chunk_of(origin);
        for (int radius = 0; !spread.empty() && radius <= 100; ++radius) {
            bool found = false;
            for (const auto i : spread) {
                const auto& entry = sets[i];
                bool stop = false;
                for (int dx = -radius; dx <= radius && !stop; ++dx) {
                    const auto stride = std::abs(dx) == radius ? 1 : 2 * radius;
                    for (int dz = -radius; dz <= radius; dz += stride) {
                        const Pos probe{here.x + dx * entry.spacing, here.z + dz * entry.spacing};
                        const auto at = entry.candidate(layout.seed(), probe);
                        if (!at) continue;
                        auto ok = visit(i, *at);
                        if (!ok) return std::unexpected(ok.error());
                        if (*ok) {
                            found = stop = true;
                            break;
                        }
                    }
                }
            }
            if (found) break;
        }
    }

    if (tag || !planned.contains(name)) {
        for (const auto& [pos, index] : source.engine.structure_origins(level)) {
            if (index.starts().size() > scans_) return std::unexpected("Structure query limit exceeded.");
            scans_ -= index.starts().size();
            for (const auto& start : index.starts()) {
                if (!matches(start.id) || planned.contains(start.id)) continue;
                recognized = true;
                if (start.valid()) record(start.id, start_position(pos, start.id));
            }
        }
    }
    if (!recognized) return Result{};
    return result;
}

} // namespace circuit::server
