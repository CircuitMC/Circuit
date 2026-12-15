// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <optional>
#include <string_view>

namespace circuit::gameplay {
namespace {
// Only default states with no block entity, fluid or placement work.
// Never silently replace a state that the selected release cannot resolve.
std::optional<BlockState> terrain(const contracts::VersionBundle& bundle, std::string_view name) {
    if (name == "minecraft:air") return blocks::air();
    if (name == "minecraft:stone") return blocks::stone();
    if (name == "minecraft:glass") return blocks::glass();
    if (name == "minecraft:obsidian") return blocks::obsidian();
    if (name != "minecraft:bedrock" && name != "minecraft:dirt" && name != "minecraft:grass_block" &&
        name != "minecraft:sandstone" && name != "minecraft:cobblestone") return {};
    const auto id = registry::find_block(bundle.schema.content_release, name);
    if (!id || modeled_block(*id)) return {};
    return BlockState::registered(registry::block(*id).default_state);
}
} // namespace

std::expected<std::vector<BlockState>, std::string> expand_flat_layers(
    const contracts::VersionBundle& bundle, std::span<const FlatLayer> layers) {
    if (layers.empty()) return std::unexpected("a flat world needs at least one layer");
    const auto height = bundle.world.height;
    std::vector<BlockState> column;
    for (const auto& layer : layers) {
        if (layer.height <= 0 || layer.height > height - 2 - static_cast<std::int32_t>(column.size()))
            return std::unexpected("flat layers need positive heights and two blocks of spawn clearance");
        const auto state = terrain(bundle, layer.block);
        if (!state) return std::unexpected("unsupported flat layer block: " + layer.block);
        column.insert(column.end(), layer.height, *state);
    }
    if (column.back() == blocks::air()) return std::unexpected("a flat world needs a solid top layer");
    return column;
}

} // namespace circuit::gameplay
