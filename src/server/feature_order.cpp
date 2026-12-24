// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_order.hpp"
#include "density_json.hpp"
#include <algorithm>
#include <array>
#include <utility>

namespace circuit::server {

std::vector<FeatureEntry> feature_order(const FeatureSchedule& schedule) {
    using density_json::unsupported;
    if (schedule.size() > 256) unsupported("feature biome count");
    // Distinct placements across the complete biome palette. Individual
    // source lists remain bounded separately by the preset compiler.
    constexpr std::size_t limit = 256;
    std::array<std::bitset<limit>, limit> next{};
    std::vector<FeatureEntry> entries;
    for (std::size_t biome = 0; biome < schedule.size(); ++biome) {
        std::size_t previous = limit;
        for (const auto& name : schedule[biome]) {
            auto it = std::ranges::find(entries, name, &FeatureEntry::id);
            if (it == entries.end()) {
                if (entries.size() == limit) unsupported("feature count");
                entries.push_back({name, {}});
                it = entries.end() - 1;
            }
            if (it->biomes.test(biome)) unsupported("repeated placement");
            it->biomes.set(biome);
            const auto index = static_cast<std::size_t>(it - entries.begin());
            if (previous != limit) next[previous].set(index);
            previous = index;
        }
    }

    // Resolve immediate successors in discovery order, then reverse the
    // postorder. For [A], [B], [A,C], [A,D,B] the streams are A,D,B,C.
    // Adding transitive edges or picking a free node at each step can
    // change both B and C even though each local list still looks valid.
    std::vector<FeatureEntry> result;
    result.reserve(entries.size());
    std::bitset<limit> active, done;
    const auto visit = [&](auto&& self, std::size_t i) -> void {
        if (done.test(i)) return;
        if (active.test(i)) unsupported("cyclic placement order");
        active.set(i);
        for (std::size_t j = 0; j < entries.size(); ++j)
            if (next[i].test(j)) self(self, j);
        active.reset(i);
        done.set(i);
        result.push_back(std::move(entries[i]));
    };
    for (std::size_t i = 0; i < entries.size(); ++i) visit(visit, i);
    std::ranges::reverse(result);
    return result;
}

} // namespace circuit::server
