// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <array>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::gameplay { class RandomSequence; }

namespace circuit::server {

// Independent position samples from the root or a named stream. Coordinates are
// absolute block positions. Sampling never advances another position.
class PositionalRandom {
public:
    explicit PositionalRandom(std::int64_t seed);
    PositionalRandom(std::int64_t seed, std::string_view key);
    [[nodiscard]] double column(std::int32_t x, std::int32_t z) const noexcept;
    [[nodiscard]] float sample(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept;
    [[nodiscard]] gameplay::RandomSequence sequence(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept;

private:
    std::array<std::uint64_t, 2> state_;
};

// A named noise definition in a data pack using the modern random source.
// Coordinates are in noise space, after the density function's scales.
// The two octave banks are immutable and independent of column visit order.
class TerrainNoise {
public:
    [[nodiscard]] static std::expected<TerrainNoise, std::string> compile(
        std::int64_t seed, std::string_view key, const auth::Json& definition);
    [[nodiscard]] double sample(double x, double y, double z) const;

private:
    friend class BlendedNoise;
    TerrainNoise() = default;
    struct Lattice {
        std::array<double, 3> offset;
        std::array<std::uint8_t, 256> permutation;
        void initialize(gameplay::RandomSequence& random);
        [[nodiscard]] double evaluate(double x, double y, double z, double step = 0.) const;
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

    explicit BlendedNoise(std::int64_t seed);
    [[nodiscard]] double sample(int x, int y, int z, const Parameters& scales) const;

private:
    std::array<TerrainNoise::Lattice, 40> basis_;
};

} // namespace circuit::server
