// SPDX-License-Identifier: AGPL-3.0-only
#include "terrain_noise.hpp"
#include "density_json.hpp"
#include <circuit/auth.hpp>
#include <circuit/gameplay/random_sequence.hpp>
#include <circuit/protocol/codec.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace circuit::server {
namespace {
using gameplay::RandomSequence;
using Seed = std::array<std::uint64_t, 2>;

Seed split(RandomSequence& random) {
    return {random.next_long(), random.next_long()};
}

RandomSequence branch(Seed seed, std::string_view key) {
    // The name chooses the stream. Reordering definitions or skipping an
    // inactive octave cannot consume any other stream's random numbers.
    const auto digest = auth::md5(key);
    for (std::size_t i = 0; i < digest.size(); ++i)
        seed[i / 8] ^= static_cast<std::uint64_t>(digest[i]) << (56 - 8 * (i % 8));
    return {seed[0], seed[1]};
}

std::string location(std::string_view key) {
    if (key.size() > 256 || !protocol::valid_identifier(key) || key.front() == ':')
        throw std::invalid_argument("invalid noise key");
    const auto separator = key.find(':');
    auto path = separator == key.npos ? key : key.substr(separator + 1);
    for (;;) {
        const auto next = path.find('/');
        const auto part = path.substr(0, next);
        if (part.empty() || part == "." || part == "..") throw std::invalid_argument("invalid noise path");
        if (next == path.npos) break;
        path.remove_prefix(next + 1);
    }
    return key.contains(':') ? std::string(key) : "minecraft:" + std::string(key);
}

// Improved gradient noise (Perlin, 2002). Quintic interpolation gives
// continuous first and second derivatives across each lattice face.
double ease(double t) {
    return t * t * t * (t * (6. * t - 15.) + 10.);
}

double blend(double a, double b, double t) {
    return a + t * (b - a);
}

double slope(int id, double x, double y, double z) {
    // Each direction selects two axes and a sign for each projection.
    const std::array<double, 3> point{x, y, z};
    constexpr std::array<int, 16> axis_a{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1};
    constexpr std::array<int, 16> axis_b{1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 0, 2, 0, 2};
    const double u = point[axis_a[id]], v = point[axis_b[id]];
    return (id & 1 ? -u : u) + (id & 2 ? -v : v);
}
} // namespace

PositionalRandom::PositionalRandom(std::int64_t seed) {
    auto source = RandomSequence::create(seed, {}, {});
    state_ = split(source);
}

PositionalRandom::PositionalRandom(std::int64_t seed, std::string_view key) {
    auto source = RandomSequence::create(seed, {}, {});
    auto stream = branch(split(source), location(key));
    state_ = split(stream);
}

double PositionalRandom::column(std::int32_t x, std::int32_t z) const noexcept {
    return static_cast<double>(sequence(x, 0, z).next_long() >> 11) * 0x1.0p-53;
}

float PositionalRandom::sample(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept {
    return static_cast<float>(sequence(x, y, z).next_long() >> 40) * 0x1.0p-24f;
}

RandomSequence PositionalRandom::sequence(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept {
    // The X term wraps at 32 bits before sign extension. The remaining
    // operations wrap at 64 bits, with an arithmetic final shift.
    const auto xword = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(x) * 3129871U);
    const auto k = static_cast<std::uint64_t>(xword) ^ (static_cast<std::uint64_t>(z) * 116129781U) ^
                   static_cast<std::uint64_t>(y);
    const auto mixed = std::bit_cast<std::int64_t>(k * k * 42317861U + k * 11U) >> 16;
    return {state_[0] ^ static_cast<std::uint64_t>(mixed), state_[1]};
}

std::expected<TerrainNoise, std::string> TerrainNoise::compile(
    std::int64_t seed, std::string_view key, const auth::Json& definition) {
    using namespace density_json;
    try {
        const auto name = location(key);
        if (definition.kind() != Kind::object || definition.members().size() != 2) unsupported("noise definition");
        const int first = integer(definition, "firstOctave", -24, 0);
        const auto& levels = field(definition, "amplitudes");
        if (levels.kind() != Kind::array || levels.items().empty() || levels.items().size() > 32)
            unsupported("amplitude count");
        const auto count = static_cast<int>(levels.items().size());
        if (first + count - 1 > 8) unsupported("highest octave");

        auto source = RandomSequence::create(seed, {}, {});
        auto named = branch(split(source), name);
        const auto a = split(named);
        const auto b = split(named);
        const auto make = [](RandomSequence random) {
            Lattice result;
            result.initialize(random);
            return result;
        };

        TerrainNoise result;
        int start = count, end = -1;
        const double sum = std::ldexp(1., count) - 1.;
        for (int i = 0; i < count; ++i) {
            const auto& element = levels.items()[i];
            if (element.kind() != Kind::number || !(std::abs(element.as_number()) <= 16.)) unsupported("amplitude");
            if (element.as_number() == 0.) continue;
            start = std::min(start, i);
            end = i;
            const auto label = "octave_" + std::to_string(first + i);
            const double weight = std::ldexp(1., count - 1 - i) / sum;
            result.active_.push_back({make(branch(a, label)), make(branch(b, label)),
                                      std::ldexp(1., first + i), element.as_number() * weight});
        }
        // The weight denominator counts zero amplitudes. The measured gain
        // uses the span between the first and last nonzero amplitudes only.
        if (end >= 0) {
            const int span = end - start + 1;
            result.gain_ = (5. / 3.) * span / (span + 1);
        }
        return result;
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

void TerrainNoise::Lattice::initialize(RandomSequence& random) {
    for (auto& value : offset) value = static_cast<double>(random.next_long() >> 11) * 0x1p-45;
    std::iota(permutation.begin(), permutation.end(), 0);
    // The final singleton draw fixes the stream position for the next lattice.
    for (int i = 0; i < 256; ++i)
        std::swap(permutation[i], permutation[i + random.next_int(256 - i)]);
}

double TerrainNoise::Lattice::evaluate(double x, double y, double z, double step) const {
    const auto wrap = [](double q) {
        constexpr double period = 0x1p25;
        return q - std::floor(q / period + .5) * period;
    };
    const double px = wrap(x) + offset[0], py = wrap(y) + offset[1], pz = wrap(z) + offset[2];
    const int ix = static_cast<int>(std::floor(px));
    const int iy = static_cast<int>(std::floor(py));
    const int iz = static_cast<int>(std::floor(pz));
    const double u = px - ix, v = py - iy, w = pz - iz;
    const double tx = ease(u), ty = ease(v);
    // Only the projection is quantized. The interpolation weights still
    // follow the continuous Y coordinate, including below the zero plane.
    double vy = v;
    if (step > 0.) {
        const double offset_y = y >= 0. ? std::min(v, y) : v;
        vy -= std::floor(offset_y / step + 1e-7) * step;
    }
    const auto perm = [&](int n) { return permutation[static_cast<std::uint8_t>(n)]; };
    const auto at = [&](int dx, int dy, int dz) {
        const int id = perm(perm(perm(ix + dx) + iy + dy) + iz + dz) & 15;
        return slope(id, u - dx, vy - dy, w - dz);
    };
    const auto slice = [&](int dz) {
        return blend(blend(at(0, 0, dz), at(1, 0, dz), tx), blend(at(0, 1, dz), at(1, 1, dz), tx), ty);
    };
    return blend(slice(0), slice(1), ease(w));
}

double TerrainNoise::sample(double x, double y, double z) const {
    if (!(std::abs(x) <= 0x1p45 && std::abs(y) <= 0x1p45 && std::abs(z) <= 0x1p45))
        throw std::invalid_argument("noise coordinates out of range");
    // The spatial ratio and gain were fitted to threshold heights from
    // the custom ridge preset. Both banks have independent permutations.
    constexpr double ratio = 337. / 331.;
    const double rx = x * ratio, ry = y * ratio, rz = z * ratio;
    double a = 0., b = 0.;
    for (const auto& octave : active_) {
        const auto f = octave.frequency;
        a += octave.weight * octave.left.evaluate(x * f, y * f, z * f);
        b += octave.weight * octave.right.evaluate(rx * f, ry * f, rz * f);
    }
    return gain_ * (a + b);
}

BlendedNoise::BlendedNoise(std::int64_t seed) {
    auto root = RandomSequence::create(seed, {}, {});
    auto field = branch(split(root), "minecraft:terrain");
    for (auto& lattice : basis_) lattice.initialize(field);
}

double BlendedNoise::sample(int x, int y, int z, const Parameters& scales) const {
    // The selector varies at a different rate from the two relief fields.
    // The spacing of vertical gradient steps follows each field's Y scale.
    const double horizontal = 684.412 * scales.horizontal;
    const double vertical = 684.412 * scales.vertical;
    const double step = vertical * scales.smear;
    const double sx = x * horizontal, sy = y * vertical, sz = z * horizontal;
    const auto sum = [&](int start, int count, double px, double py, double pz, double spacing) {
        double value = 0., frequency = 1.;
        for (int i = 0; i < count; ++i) {
            const auto& lattice = basis_[start + i];
            value += lattice.evaluate(px * frequency, py * frequency, pz * frequency, spacing * frequency) / frequency;
            frequency *= .5;
        }
        return value;
    };
    const double selector = sum(32, 8, sx / scales.horizontal_divisor, sy / scales.vertical_divisor,
                                sz / scales.horizontal_divisor, step / scales.vertical_divisor);
    const double t = (selector / 10. + 1.) * .5;
    // Outside the transition, only one bank contributes.
    const auto relief = [&](int start) { return sum(start, 16, sx, sy, sz, step) * 0x1p-16; };
    if (t <= 0.) return relief(0);
    if (t >= 1.) return relief(16);
    return blend(relief(0), relief(16), t);
}

} // namespace circuit::server
