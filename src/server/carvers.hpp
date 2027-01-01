// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "aquifer.hpp"
#include "feature_order.hpp"
#include "tile_cache.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/biomes.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <array>
#include <bitset>
#include <optional>

namespace circuit::server::carving {

// Sampling a constant does not advance the source stream. Keep the
// provider kind even when the two endpoints happen to coincide.
struct Scalar {
    enum class Shape { constant, uniform, trapezoid };
    float low{}, high{}, plateau{};
    Shape shape{};
    [[nodiscard]] float sample(gameplay::LevelRandom&) const;
};

struct Height {
    int low{}, high{}, plateau{-1};
    bool constant{};
    [[nodiscard]] int sample(gameplay::LevelRandom&) const;
};

struct Config {
    enum class Kind { cave, nether, canyon };
    Kind kind{};
    float chance{};
    Height origin;
    int lava{};
    std::bitset<256> target;
    Scalar stretch, horizontal, vertical, floor;
    Scalar tilt, thickness, distance;
    int smooth{};
    float base{}, center{};
};

// One sequence per source biome. Each sequence references the same
// compiled definitions but has its own ordinals for seed derivation.
struct Program {
    std::uint64_t seed{};
    contracts::WorldShape shape{};
    int sea{};
    bool lava_sea{};
    std::uint8_t cave_air{}, water{}, lava{}, grass{}, dirt{}, mycelium{};
    bool dry_cover{}; // soil under a flooded cell stays dirt, generator revision `placement`
    std::vector<Config> definitions;
    std::vector<std::vector<std::size_t>> sequences;
    gameplay::BiomeField::Handle biomes;
    std::optional<Aquifer> aquifer;
    // Each source chooses all its paths from the same quart cell.
    using Sources = TileCache<std::uint8_t, 32>;
    std::shared_ptr<Sources> sources = std::make_shared<Sources>();

    [[nodiscard]] bool empty() const { return definitions.empty(); }
    void apply(contracts::ChunkPos, gameplay::Terrain::Cells&) const;
};

[[nodiscard]] std::vector<std::string> references(const auth::Json& entries);
[[nodiscard]] Program compile(const contracts::VersionBundle&, const data::DataPacks&, const FeatureSchedule&,
                              std::uint64_t seed, contracts::WorldShape shape, int sea, bool lava,
                              gameplay::BiomeField::Handle biomes, const std::optional<Aquifer>&,
                              std::vector<std::string>& materials);

} // namespace circuit::server::carving
