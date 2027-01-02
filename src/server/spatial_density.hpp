// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "level_mask.hpp"
#include "terrain_noise.hpp"
#include "preliminary_surface.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/contracts/ids.hpp>
#include <array>
#include <cstdint>
#include <expected>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace circuit::server {

// Which blocks of a column are solid, by level from the bottom and z * 16 + x in
// each, and the density of some of them.
struct Solids {
    Solids() = default;
    explicit Solids(std::size_t blocks) : solid(blocks) {}
    // All of a column whose density is known. Refuses a value that is not finite.
    Solids(std::span<const double> column);
    Solids(const std::vector<double>& column) : Solids(std::span(column)) {}

    std::vector<std::uint8_t> solid;
    std::unique_ptr<double[]> density;
    std::size_t measured{}; // blocks that needed a value of their own
};

// One immutable, fully resolved expression graph per preset. Sampling a
// chunk allocates scratch storage local to that call (density_lines.hpp). There is no mutable
// random stream or dependency on the state of any neighbouring chunk.
class SpatialDensity {
public:
    using Definitions = std::map<std::string, std::string>;
    [[nodiscard]] static std::expected<SpatialDensity, std::string> compile(
        const auth::Json& expression, const Definitions& functions, const Definitions& noises,
        std::int64_t seed, contracts::WorldShape shape, int cell_width, int cell_height,
        NoiseRandom mode = NoiseRandom::modern);

    [[nodiscard]] bool uses_noise() const noexcept;
    // Direct quart samples match the column when no interpolator
    // requires the enclosing global cell's eight corner values.
    [[nodiscard]] bool direct_quart() const noexcept;
    // Whether one point answers for every height above and below it.
    [[nodiscard]] bool constant_y() const noexcept;

    // The reusable scratch of direct queries, for one caller at a time. It
    // remembers the last position of the last function that used it.
    class Work;

    // Direct point queries never sample a mutable neighbour.
    [[nodiscard]] double point(int x, int y, int z, Work& work) const;
    [[nodiscard]] std::optional<int> preliminary_height(int x, int z, Work& work) const;

    // Scan the initial density at each chunk corner, west to east
    // on the north side followed by west to east on the south side.
    [[nodiscard]] PreliminarySurface preliminary_surface(contracts::ChunkPos pos) const;

    // Y-major, bottom first. The horizontal index is z * 16 + x.
    [[nodiscard]] std::vector<double> column(contracts::ChunkPos pos) const;
    // The same column for a reader that only tells solid from open. It has the
    // density of the open blocks at the levels marked in `exact` and nowhere else.
    [[nodiscard]] Solids ground(contracts::ChunkPos pos, const TileLevels& exact) const;
    // The density at the wanted levels of each block, in Z,X order. A noise
    // cell whose values all lie from `low` to `high` may be left out, and has
    // zeros. Levels that nobody wants have no value, and must not be read.
    [[nodiscard]] std::unique_ptr<double[]> sparse(contracts::ChunkPos pos, const BlockLevels& wanted, double low, double high) const;
    // The lower corner of each 4 by 4 by 4 biome cell, in the same order.
    [[nodiscard]] std::vector<double> quart_column(contracts::ChunkPos pos) const;
    // Include one cell from each adjoining column, keeping the same
    // vertical extent. A row is six cells wide and starts at x = -4.
    [[nodiscard]] std::vector<double> quart_window(contracts::ChunkPos pos) const;

private:
    struct Plan;
    std::shared_ptr<const Plan> plan_;
    explicit SpatialDensity(std::shared_ptr<const Plan> plan) : plan_(std::move(plan)) {}
};

// Whether no sample is infinite or missing.
[[nodiscard]] bool finite(std::span<const double> samples) noexcept;

class SpatialDensity::Work {
public:
    Work();
    ~Work();
    Work(const Work&);
    Work(Work&&) noexcept;
    Work& operator=(const Work&);
    Work& operator=(Work&&) noexcept;

private:
    friend class SpatialDensity;
    struct Lines;
    std::unique_ptr<Lines> lines_;
    Lines& of(const std::shared_ptr<const Plan>& plan);
};
} // namespace circuit::server
