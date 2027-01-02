// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "spatial_density.hpp"
#include "terrain_noise.hpp"
#include <functional>
#include <memory>
#include <optional>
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
    // Needs the density only in the open cells of `pressure`, where pools of
    // different heights meet.
    [[nodiscard]] Cells fill(contracts::ChunkPos pos, const Solids& ground) const;
    [[nodiscard]] TileLevels pressure(contracts::ChunkPos pos) const;

private:
    struct Field;
    std::shared_ptr<const Field> field_;
};

// What a column is made of before its surface: which cells are solid, and what
// fills the others if the level has aquifers.
struct Ground {
    Solids solids;
    Aquifer::Cells local;
};
[[nodiscard]] Ground survey_ground(const SpatialDensity& field, const std::optional<Aquifer>& aquifer, contracts::ChunkPos pos);

} // namespace circuit::server
