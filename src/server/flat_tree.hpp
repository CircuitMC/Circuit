// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/tree_selector.hpp>
#include <optional>

namespace circuit::server {

struct TreePlacement {
    gameplay::FlatTree tree;
    bool biome_filter{};
    bool ocean_floor{};
    std::optional<std::int32_t> max_water_depth;
    gameplay::TreeSoil soil{};
    std::optional<gameplay::TreeSelector> selector;
};
[[nodiscard]] std::expected<TreePlacement, std::string> read_tree_placement(
    const data::DataPacks&, std::string_view placed_feature);

// Resolve only the explicitly selected biome and its two feature
// references. Unsupported decoration stacks must not become bare terrain.
std::expected<gameplay::FlatTree, std::string> read_flat_tree(const data::DataPacks& packs, std::string_view biome);

} // namespace circuit::server
