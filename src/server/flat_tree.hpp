// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/flat.hpp>
#include <optional>

namespace circuit::server {

// A biome modifier tests membership of the *placed* feature. Two
// different placements of the same tree retain different identities.
struct TreePlacement {
    gameplay::FlatTree tree;
    std::string id;
    bool biome_filter{};
    bool ocean_floor{};
    std::optional<std::int32_t> max_water_depth;
};
[[nodiscard]] std::expected<TreePlacement, std::string> read_tree_placement(
    const data::DataPacks&, std::string_view biome, bool underground_checked = false);

// Resolve only the explicitly selected biome and its two feature
// references. Unsupported decoration stacks must not become bare terrain.
std::expected<gameplay::FlatTree, std::string> read_flat_tree(const data::DataPacks& packs, std::string_view biome);

} // namespace circuit::server
