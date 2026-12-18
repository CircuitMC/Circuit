// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <array>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::server {

// A named noise definition in a data pack using the modern random source.
// Coordinates are in noise space, after the density function's scales.
// The two octave banks are immutable and independent of column visit order.
class TerrainNoise {
public:
    [[nodiscard]] static std::expected<TerrainNoise, std::string> compile(
        std::int64_t seed, std::string_view key, const auth::Json& definition);
    [[nodiscard]] double sample(double x, double y, double z) const;

private:
    TerrainNoise() = default;
    struct Lattice {
        std::array<double, 3> offset;
        std::array<std::uint8_t, 256> permutation;
        [[nodiscard]] double evaluate(double x, double y, double z) const;
    };
    struct Octave {
        Lattice left, right;
        double frequency{}, weight{};
    };
    std::vector<Octave> active_;
    double gain_{};
};

} // namespace circuit::server
