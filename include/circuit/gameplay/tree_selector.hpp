// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <optional>
#include <vector>

namespace circuit::gameplay {

// A selector runs once at the placed position. In an ordered selector the
// final entry is the fallback. A child can filter the site after selection.
struct TreeSelector {
    enum class Kind { uniform, either, ordered };
    struct Entry {
        FlatTree tree;
        TreeSoil soil;
        float chance{};
    };
    Kind kind{};
    std::vector<Entry> entries;
    static constexpr std::size_t max_entries = 64;
};

// The position in the vector is the vegetation index, even if the
// corresponding mask excludes every candidate in a particular column.
struct TreeLayer {
    FlatTree tree;
    Terrain::TreeMask mask;
    std::optional<std::int32_t> max_water_depth;
    bool ocean_floor{};
    TreeSoil soil;
    std::optional<TreeSelector> selection;
};

} // namespace circuit::gameplay
