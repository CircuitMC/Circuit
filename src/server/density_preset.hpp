// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/biomes.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <expected>
#include <string>
#include <string_view>

namespace circuit::server {

[[nodiscard]] bool density_preset_name(std::string_view name);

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
    bool allow_biomes = false, gameplay::ClimateTies ties = gameplay::ClimateTies::column);

} // namespace circuit::server
