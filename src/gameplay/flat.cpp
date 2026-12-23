// SPDX-License-Identifier: AGPL-3.0-only
#include "internal.hpp"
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
    if (!name.starts_with("minecraft:")) return {};
    const auto id = registry::find_block(bundle.schema.content_release, name);
    if (!id || modeled_block(*id)) return {};
    const auto block = registry::block(*id);
    const auto state = block.default_state;
    const auto result = BlockState::registered(state);
    // These substrates have an unambiguous default state. Snowy surfaces
    // start uncovered, roots use their default axis and mud keeps its
    // reduced collision height. None needs a scheduled installation tick.
    if (name == "minecraft:grass_block" || name == "minecraft:mycelium" || name == "minecraft:podzol" ||
        name == "minecraft:mud" || name == "minecraft:muddy_mangrove_roots") return result;

    // Restrict general layers to single-state, opaque cubes. Generation
    // installs rows directly, without scheduling any placement effects.
    if (!block.opaque || block.state_count != 1 || registry::collision(state) != registry::Collision::full ||
        !registry::block_entity_type(state).empty() || registry::light_emission(state) ||
        registry::light_dampening(state) != 15 || !registry::motion_blocking(state) ||
        detail::falls(result) || takes_random_ticks(result))
        return {};
    // Live coral needs a scheduled water check even without random ticks.
    if (name.ends_with("_coral_block") && !name.starts_with("minecraft:dead_")) return {};
    return result;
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
