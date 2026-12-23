// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "structure_program.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>

namespace circuit::server::jigsaw {
struct SurfaceBand {
    enum class Kind { cells, slices, settlements, forts, holds, temples, reefs, towers, manors };
    Kind kind{};
    unsigned begin{}, end{std::numeric_limits<unsigned>::max()};

    [[nodiscard]] bool contains(const Root& script) const noexcept {
        return begin <= script.order && script.order < end;
    }
};

// Keep a single immutable input for neighbouring entries using the
// same rendering pass. Never move a surface family across a different
// renderer when compiling a mixed set of templates.
inline std::vector<SurfaceBand> surface_bands(const Catalog& catalog, unsigned stage = 4) {
    using enum SurfaceBand::Kind;
    if (std::ranges::none_of(catalog.scripts,[stage](const auto& row) {
            return row.second.step() == stage && (row.second.settlement.has_value() || row.second.masonry());
        })) {
        if (stage != 4) return {{cells}};
        return {{cells},{slices}};
    }
    std::map<unsigned,SurfaceBand::Kind> order;
    for (const auto& [id,script] : catalog.scripts) {
        if (script.step() != stage) continue;
        const auto family = script.mansion ? manors : script.city ? towers : script.monument ? reefs : script.temple != Temple::none ? temples : script.stronghold ? holds : script.fortress ? forts : script.settlement ? settlements :
                            script.sliced() ? slices : cells;
        if (!order.emplace(script.order,family).second)
            throw std::invalid_argument("duplicate surface placement index");
    }
    std::vector<SurfaceBand> result;
    for (const auto& [key,family] : order) if (result.empty() || result.back().kind != family) {
        if (result.size() >= 24) throw std::invalid_argument("excessive interleaved surface passes");
        if (!result.empty()) result.back().end = key;
        result.push_back({family,key});
    }
    return result;
}
} // namespace circuit::server::jigsaw
