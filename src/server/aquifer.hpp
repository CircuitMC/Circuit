// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "spatial_density.hpp"
#include "terrain_noise.hpp"
#include <functional>
#include <memory>
#include <span>

namespace circuit::server {

// The material before surface painting. A wall is ordinary solid fill.
enum class AquiferCell : std::uint8_t { air, solid, water, lava };

// The local pressure field owns no generated columns or mutable random
// stream. Adjacent requests regenerate the same shared sites.
class Aquifer {
public:
    using Cells = std::vector<AquiferCell>;
    Aquifer(const auth::Json& router, const SpatialDensity::Definitions& functions,
            const SpatialDensity::Definitions& noises, std::int64_t seed,
            contracts::WorldShape shape, int width, int height, int sea, bool lava,
            NoiseRandom mode = NoiseRandom::modern);
    [[nodiscard]] std::function<bool(contracts::BlockPos)> contact_probe(contracts::ChunkPos pos) const;
    [[nodiscard]] std::function<AquiferCell(contracts::BlockPos)> cavity_probe(contracts::ChunkPos pos) const;
    [[nodiscard]] Cells fill(contracts::ChunkPos pos, std::span<const double> density) const;

private:
    struct Field;
    std::shared_ptr<const Field> field_;
};

} // namespace circuit::server
