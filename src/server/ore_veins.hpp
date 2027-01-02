// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "spatial_density.hpp"
#include "terrain_noise.hpp"
#include <circuit/gameplay/terrain.hpp>
#include <array>
#include <optional>
#include <span>
#include <vector>

namespace circuit::server {
enum class AquiferCell : std::uint8_t;

// The router determines the shape of a vein. Material choice is a
// separate positional stream and never depends on chunk admission order.
class OreVeins {
public:
    using Definitions = SpatialDensity::Definitions;
    OreVeins(const auth::Json& router, const Definitions& functions, const Definitions& noises,
             std::int64_t seed, contracts::WorldShape shape, int width, int height,
             std::vector<std::string>& materials, NoiseRandom mode = NoiseRandom::modern);
    void apply(contracts::ChunkPos pos, std::span<const std::uint8_t> ground, std::span<const AquiferCell> local,
               std::span<gameplay::Terrain::MaterialId> result) const;

private:
    struct Channel {
        std::optional<SpatialDensity> field;
        double constant{};
    };
    struct Materials {
        std::uint8_t rock, ore, raw;
    };
    std::array<Channel, 3> channels_;
    Materials copper_, iron_;
    PositionalRandom source_;
    contracts::WorldShape shape_, window_;
};
} // namespace circuit::server
