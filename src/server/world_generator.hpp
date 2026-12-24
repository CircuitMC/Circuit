// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <circuit/gameplay/world_generator.hpp>

namespace circuit::server {

// The generator service of a world. `terrain` is null in a world of flat
// layers, which places features only. The packs outlive the result.
[[nodiscard]] gameplay::WorldGenerator::Handle world_generator(
    const contracts::VersionBundle&, const data::DataPacks&, gameplay::Terrain::Handle terrain, std::uint64_t seed);

} // namespace circuit::server
