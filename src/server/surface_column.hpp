// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "spatial_density.hpp"
#include "terrain_noise.hpp"
#include "preliminary_surface.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/flat.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <array>
#include <bitset>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

namespace circuit::server {
struct BiomeMap;
enum class AquiferCell : std::uint8_t;

// First free height above solid fill and global or local fluids.
// The values are offsets from the bottom of the density column.
[[nodiscard]] std::array<int, 256> density_heights(contracts::WorldShape, int sea_level,
    std::span<const std::uint8_t> solid, std::span<const AquiferCell> local);

// A dry, fixed-plains overworld with a height-only solid mask. Each
// condition sees the original run depths, never earlier replacements.
[[nodiscard]] std::expected<gameplay::FlatLayers, std::string> surface_column(
    const contracts::VersionBundle& bundle, const auth::Json& rule,
    std::string_view fill, std::span<const double> density);

// A compiled graph owns its materials and its named noise banks. Painting
// requires no registry or JSON lookups, including at a new chunk boundary.
class SpatialSurface {
public:
    // With aquifers disabled the global level is the first dry Y.
    struct Sea {
        int level;
        bool lava;
        bool local{};
    };
    using Definitions = std::map<std::string, std::string>;
    [[nodiscard]] static std::expected<SpatialSurface, std::string> compile(
        const contracts::VersionBundle& bundle, const auth::Json& rule, std::string_view fill,
        std::int64_t seed, const Definitions& noises, const BiomeMap* biomes = nullptr,
        std::optional<Sea> sea = {}, std::span<const float> temperatures = {},
        NoiseRandom mode = NoiseRandom::modern,
        std::optional<contracts::WorldShape> builtin_shape = {}, std::bitset<256> frozen = {});
    [[nodiscard]] std::span<const std::string> materials() const noexcept;
    [[nodiscard]] bool uses_noise() const noexcept;
    [[nodiscard]] bool needs_preliminary_surface() const noexcept;
    [[nodiscard]] gameplay::Terrain::Cells paint(contracts::ChunkPos pos, const Solids& ground,
                                                std::optional<PreliminarySurface> corners = {},
                                                std::span<const AquiferCell> local = {}) const;

private:
    struct Plan;
    std::shared_ptr<const Plan> plan_;
    explicit SpatialSurface(std::shared_ptr<const Plan> plan) : plan_(std::move(plan)) {}
};

} // namespace circuit::server
