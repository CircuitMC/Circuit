// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/level_random.hpp>
#include <circuit/gameplay/random_sequence.hpp>
#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace circuit::server {
// Coordinate-only seed used independently of the level RNG.
std::uint64_t terrain_position_seed(std::int32_t x, std::int32_t y, std::int32_t z) noexcept;


// The original Nether climate has two sequential gradient banks. All
// other legacy fields keep their ordinary named initializers.
// A state provider has its own explicit seed, with no named world branch.
enum class NoiseRandom { modern, legacy, nether_climate, provider };

// Every column shares one sequence of clay layers. The offset is local
// to the column, so the sequence never advances during terrain sampling.
struct ClayBands {
    static constexpr std::array<std::string_view, 7> materials{
        "minecraft:terracotta", "minecraft:orange_terracotta", "minecraft:yellow_terracotta",
        "minecraft:brown_terracotta", "minecraft:red_terracotta", "minecraft:white_terracotta",
        "minecraft:light_gray_terracotta"};
    std::array<std::uint8_t, 192> layers{};

    explicit ClayBands(std::int64_t seed);
    [[nodiscard]] std::uint8_t at(std::int32_t y, double noise) const;
};
// Independent position samples from the root or a named stream. Coordinates are
// absolute block positions. Sampling never advances another position.
class PositionalRandom {
public:
    explicit PositionalRandom(std::int64_t seed, NoiseRandom mode = NoiseRandom::modern);
    PositionalRandom(std::int64_t seed, std::string_view key, NoiseRandom mode = NoiseRandom::modern);
    [[nodiscard]] double column(std::int32_t x, std::int32_t z) const noexcept;
    [[nodiscard]] float sample(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept;
    class Stream {
    public:
        [[nodiscard]] float next_float() noexcept;
        [[nodiscard]] double next_double() noexcept;
        [[nodiscard]] std::int32_t next_int(std::int32_t bound) noexcept;

    private:
        friend class PositionalRandom;
        std::variant<gameplay::RandomSequence, gameplay::LevelRandom> source_;
    };
    [[nodiscard]] Stream sequence(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept;

private:
    std::array<std::uint64_t, 2> state_{};
    NoiseRandom mode_;
};

// A named noise definition in a data pack with an explicit random source.
// Coordinates are in noise space, after the density function's scales.
// The two octave banks are immutable and independent of column visit order.
class TerrainNoise {
public:
    [[nodiscard]] static std::expected<TerrainNoise, std::string> compile(
        std::int64_t seed, std::string_view key, const auth::Json& definition,
        NoiseRandom mode = NoiseRandom::modern);
    [[nodiscard]] double sample(double x, double y, double z) const;
    // The same values at several heights, which costs much less for each.
    void line(double x, std::span<const double> y, double z, double* out) const;
    // The values at Y=0 above the 16 by 16 blocks from (x, z) on, in Z,X order.
    void sheet(int x, int z, std::span<double, 256> out) const;
    // No value has a larger magnitude. The distances along one axis, weighted
    // over the corners of a cell, add up to a half at most, and no gradient
    // counts an axis twice: three halves for each bank, and room for rounding.
    [[nodiscard]] double limit() const noexcept;

private:
    friend class BlendedNoise;
    TerrainNoise() = default;
    struct Lattice {
        std::array<double, 3> offset;
        std::array<std::uint8_t, 256> permutation;
        template<class Generator> void initialize(Generator& random);
        // Add weight * gradient(x, y * scale, z) for each height.
        void accumulate(double x, std::span<const double> y, double scale, double z, double step, double weight, double* sum) const;
        // Add weight * gradient(x[i], 0, z[j]) to sum[j * 16 + i].
        void accumulate(std::span<const double, 16> x, std::span<const double, 16> z, double weight, double* sum) const;
    };
    struct Octave {
        Lattice left, right;
        double frequency{}, weight{};
    };
    std::vector<Octave> active_;
    double gain_{};
};

// The legacy terrain blend uses three consecutive banks on a single
// stream. All uses in a world share the same unscaled lattice samples.
class BlendedNoise {
public:
    struct Parameters {
        double horizontal, vertical, horizontal_divisor, vertical_divisor, smear;
    };

    // The steps along Y can bring one projection up to one.
    static constexpr double limit = 2.0001;

    explicit BlendedNoise(std::int64_t seed, NoiseRandom mode = NoiseRandom::modern);
    // One value for each height above a point.
    void line(int x, std::span<const double> y, int z, const Parameters& scales, double* out) const;
    // An interval around each of them, from the few octaves with the most weight.
    void estimate(int x, std::span<const double> y, int z, const Parameters& scales, double* low, double* high) const;

private:
    void sum(std::size_t start, int first, int last, double x, std::span<const double> y, double z, double spacing, double* value) const;
    std::array<TerrainNoise::Lattice, 40> basis_;
};

} // namespace circuit::server
