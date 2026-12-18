// SPDX-License-Identifier: AGPL-3.0-only
#include "flat_tree.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>

namespace circuit::gameplay {
namespace {
// Only the provider and placement combinations compiled by the pack
// reader. Never infer a tree's schema from a suffix alone.
bool tree_blocks(const FlatTree& t) {
    const auto wood = t.log == "minecraft:oak_log" || t.log == "minecraft:birch_log";
    const auto leaves = t.leaves == "minecraft:oak_leaves" || t.leaves == "minecraft:birch_leaves";
    return wood && leaves;
}
} // namespace

std::expected<flat_detail::TreePalette, std::string> flat_detail::tree_palette(
    const contracts::VersionBundle& bundle, const FlatTree& tree) {
    const auto trunk = registry::find_block(bundle.schema.content_release, tree.log);
    const auto foliage = registry::find_block(bundle.schema.content_release, tree.leaves);
    if (!trunk || !foliage) return std::unexpected("unavailable tree block");
    const std::array axis{registry::Property{"axis", "y"}};
    const auto log = registry::state_of(*trunk, axis);
    if (!log) return std::unexpected("invalid straight trunk");
    TreePalette leaves{};
    leaves[0] = BlockState::registered(*log);
    for (int distance = 1; distance <= 7; ++distance) {
        const std::array fields{registry::Property{"distance", std::to_string(distance)},
                                registry::Property{"persistent", "false"}, registry::Property{"waterlogged", "false"}};
        const auto leaf = registry::state_of(*foliage, fields);
        if (!leaf) return std::unexpected("invalid leaf provider");
        leaves[distance] = BlockState::registered(*leaf);
    }
    return leaves;
}

std::expected<FlatDecorations, std::string> flat_decorations(
    const contracts::VersionBundle& bundle, std::span<const FlatLayer> layers, const FlatTree& tree) {
    if (tree.varies()) return std::unexpected("variable tree placement requires a seeded grove");
    return flat_detail::tree_shape(bundle, layers, tree);
}

std::expected<FlatDecorations, std::string> flat_detail::tree_shape(
    const contracts::VersionBundle& bundle, std::span<const FlatLayer> layers, const FlatTree& tree) {
    if (tree.blob && (tree.radius != 2 || tree.crown_height != 3))
        return std::unexpected("unsupported blob crown geometry");
    if (layers.empty() || layers.back().block != "minecraft:dirt")
        return std::unexpected("fixed trees require dirt on top of the flat layers");
    const auto base = expand_flat_layers(bundle, layers);
    if (!base) return std::unexpected(base.error());
    if (!tree_blocks(tree) || tree.height < 3 || tree.height > 16 ||
        tree.crown_height < 2 || tree.crown_height >= tree.height || tree.radius < 1 || tree.radius > 3)
        return std::unexpected("unsupported fixed tree geometry or block provider");
    const int root = bundle.world.min_y + static_cast<int>(base->size());
    if (!bundle.world.contains_y(root + tree.height + 1))
        return std::unexpected("fixed trees require vertical clearance");
    const auto palette = flat_detail::tree_palette(bundle, tree);
    if (!palette) return std::unexpected(palette.error());

    // Complete a tree in relative coordinates. A negative coordinate
    // contributes to the previous column. Folding it into local space is
    // equivalent to clipping the next column's tree into this column.
    // No step reads the active world or places blocks in a neighbour.
    std::map<contracts::BlockPos, BlockState> local;
    for (int h = 0; h < tree.height; ++h)
        local.emplace(contracts::BlockPos{0, root + h, 0}, (*palette)[0]);
    for (int depth = 0; depth <= tree.crown_height; ++depth) {
        const int radius = tree.blob ? 1 + depth / 2 :
                           tree.radius + (depth != 0 && depth != tree.crown_height);
        for (int x = -radius; x <= radius; ++x)
            for (int z = -radius; z <= radius; ++z) {
                if (!x && !z && depth) continue;
                const int dx = 2 * std::abs(x) + 1, dz = 2 * std::abs(z) + 1;
                if (!tree.blob && dx * dx + dz * dz > 4 * radius * radius) continue;
                // Horizontal distance to the log, plus one for the cap.
                const int distance = std::abs(x) + std::abs(z) + (depth == 0);
                if (distance < 1 || distance > 6) return std::unexpected("unsupported leaf distance");
                const contracts::BlockPos p{x & 15, root + tree.height - depth, z & 15};
                if (!local.emplace(p, (*palette)[distance]).second) return std::unexpected("overlapping tree crowns");
            }
    }
    return FlatDecorations(local.begin(), local.end());
}

} // namespace circuit::gameplay
