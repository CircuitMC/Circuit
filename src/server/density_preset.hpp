// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "generator_revision.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/biomes.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <expected>
#include <string>
#include <string_view>

namespace circuit::server {

// External resource names exclude the reserved vanilla namespace.
[[nodiscard]] bool density_preset_name(std::string_view name);

// Only the top-level level-type and saved world record can use these
// built-in names. They never grant access to a namespaced external file.
[[nodiscard]] constexpr bool builtin_world_preset(std::string_view name) noexcept {
    return name == "minecraft:normal" || name == "minecraft:large_biomes" || name == "minecraft:amplified";
}

[[nodiscard]] inline bool world_preset_name(std::string_view name) {
    return builtin_world_preset(name) || density_preset_name(name);
}

[[nodiscard]] constexpr bool world_experiment(std::string_view name) noexcept {
    return name == "trade_rebalance" || name == "redstone_experiments" || name == "minecart_improvements";
}

// A nested feature pack comes from the same verified archive. An extra
// directory or zip could replace a dependency of the noise graph.
[[nodiscard]] inline bool original_world_packs(const contracts::VersionBundle& bundle, const data::DataPacks& packs) {
    const auto flag = packs.builtin_experiment();
    const auto& stack = packs.packs();
    return stack.size() == (flag.empty() ? 1u : 2u) && stack.front().name == "vanilla" &&
        (flag.empty() || (world_experiment(flag) && stack.back().name == flag)) &&
        packs.biome_parameters(bundle, "minecraft:overworld") && packs.biome_parameters(bundle, "minecraft:nether");
}

// The same archive below any number of external packs. The compiled preset
// reads the merged stack; a part Circuit cannot generate refuses the world.
[[nodiscard]] inline bool layered_world_packs(const contracts::VersionBundle& bundle, const data::DataPacks& packs) {
    return original_world_packs(bundle, packs) ||
        (packs.builtin_experiment().empty() && packs.packs().size() > 1 && packs.packs().front().name == "vanilla" &&
         packs.biome_parameters(bundle, "minecraft:overworld") && packs.biome_parameters(bundle, "minecraft:nether"));
}

// Compile a named, height-only overworld into immutable runs shared by
// all columns. The caller keeps the preset and data pack identity in
// addition to the runs. Such a world is not an Anvil flat generator.
[[nodiscard]] std::expected<gameplay::FlatLayers, std::string> read_density_preset(
    const contracts::VersionBundle& bundle, const data::DataPacks& packs, std::string_view preset);

// Named, seeded spatial fields are evaluated once per new column. A
// dry height-only graph must still satisfy the original layer constraints.
// Profiles with a nonempty sea always use the spatial representation.
// Enable biome sampling only when the caller can preserve the field.
[[nodiscard]] std::expected<gameplay::Terrain::Handle, std::string> read_spatial_preset(
    const contracts::VersionBundle& bundle, const data::DataPacks& packs, std::string_view preset, std::uint64_t seed,
    bool allow_biomes = false, gameplay::ClimateTies ties = gameplay::ClimateTies::column,
    bool structures = false, GeneratorRevision revision = GeneratorRevision::original);

} // namespace circuit::server
