// SPDX-License-Identifier: AGPL-3.0-only
#include "terrain_noise.hpp"
#include "density_json.hpp"
#include <circuit/auth.hpp>
#include <circuit/protocol/codec.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>

namespace circuit::server {
namespace {
using gameplay::RandomSequence;
using gameplay::LevelRandom;

double unit_double(LevelRandom& source) noexcept { return source.next_double(); }
double unit_double(RandomSequence& source) noexcept {
    return static_cast<double>(source.next_long() >> 11) * 0x1p-53;
}

std::uint64_t position(std::int32_t x, std::int32_t y, std::int32_t z) noexcept {
    // The X term wraps at 32 bits before sign extension. The remaining
    // operations wrap at 64 bits, with an arithmetic final shift.
    const auto xword = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(x) * 3129871U);
    const auto k = static_cast<std::uint64_t>(xword) ^ (static_cast<std::uint64_t>(z) * 116129781U) ^
                   static_cast<std::uint64_t>(y);
    const auto mixed = std::bit_cast<std::int64_t>(k * k * 42317861U + k * 11U) >> 16;
    return static_cast<std::uint64_t>(mixed);
}

// Noise resource identifiers and octave labels are ASCII. Hash in
// unsigned arithmetic, then widen the signed 32-bit result.
LevelRandom legacy_branch(std::int64_t seed, std::string_view label) {
    std::uint32_t hash{};
    for (unsigned char c : label) hash = hash * 31u + c;
    return LevelRandom(seed ^ static_cast<std::int64_t>(std::bit_cast<std::int32_t>(hash)));
}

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

// A gradient has two of the three axes, each with a sign. Along a vertical
// line only the Y term changes: the rest is one of eight sums for each of the
// four edges of a lattice cell. A gradient without Y adds -0, which keeps the
// sign of a zero.
struct Direction {
    std::uint8_t rest;
    std::uint64_t vertical, sign;
};
constexpr std::array<Direction, 16> directions = [] {
    constexpr std::uint64_t all = ~std::uint64_t{}, minus = std::uint64_t{1} << 63;
    enum : std::uint8_t { x, minus_x, z, minus_z };
    std::array<Direction, 16> result{};
    for (unsigned i = 0; i < 4; ++i) {
        result[i] = {static_cast<std::uint8_t>(i & 1 ? minus_x : x), all, i & 2 ? minus : 0};
        result[4 + i] = {static_cast<std::uint8_t>(4 + i), 0, minus};
        result[8 + i] = {static_cast<std::uint8_t>(i & 2 ? minus_z : z), all, i & 1 ? minus : 0};
    }
    result[12] = {x, all, 0};
    result[13] = {z, all, minus};
    result[14] = {minus_x, all, 0};
    result[15] = {minus_z, all, minus};
    return result;
}();

// The same gradients as factors of X, Y and Z.
constexpr std::array<std::array<double, 3>, 16> slopes = [] {
    constexpr std::array<std::array<double, 2>, 8> flat{{{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {-1, 1}, {1, -1}, {-1, -1}}};
    std::array<std::array<double, 3>, 16> result{};
    for (std::size_t i = 0; i < 16; ++i) {
        const auto& g = directions[i];
        result[i] = {flat[g.rest][0], g.vertical ? g.sign ? -1. : 1. : 0., flat[g.rest][1]};
    }
    return result;
}();

// The values of two edges, north and south, or of their bit patterns.
using Pair [[gnu::vector_size(16)]] = double;
using Bits [[gnu::vector_size(16)]] = std::int64_t;
} // namespace

std::uint64_t terrain_position_seed(std::int32_t x, std::int32_t y, std::int32_t z) noexcept {
    return position(x, y, z);
}

ClayBands::ClayBands(std::int64_t seed) {
    auto world = RandomSequence::create(seed, {}, {});
    auto random = branch(split(world), "minecraft:clay_bands");
    const int height = static_cast<int>(layers.size());
    // The solid-column probes distinguish sparse orange lines, three
    // sets of short runs and the white lines with optional gray edges.
    for (int y = -1; y < height - 1;) {
        y += 2 + random.next_int(5);
        if (y < height) layers[y] = 1;
    }
    for (std::uint8_t color : {2, 3, 4}) {
        const int count = 6 + random.next_int(10);
        for (int i = 0; i < count; ++i) {
            const int length = (color == 3 ? 2 : 1) + random.next_int(3);
            const int y = random.next_int(height);
            std::fill_n(layers.begin() + y, std::min(length, height - y), color);
        }
    }
    const int count = 9 + random.next_int(7);
    int y = 0;
    for (int i = 0; i < count && y < height; ++i) {
        layers[y] = 5;
        if (y > 0 && (random.next_long() & 1)) layers[y - 1] = 6;
        if (y + 1 < height && (random.next_long() & 1)) layers[y + 1] = 6;
        y += 4 + random.next_int(16);
    }
}

std::uint8_t ClayBands::at(std::int32_t y, double noise) const {
    // Round halves toward positive infinity, then wrap below zero.
    if (!std::isfinite(noise)) throw std::invalid_argument("non-finite clay displacement");
    const auto period = static_cast<int>(layers.size());
    const int offset = static_cast<int>(std::floor(std::fmod(noise, period) * 4. + .5));
    const int row = (y % period + offset) % period;
    return layers[row < 0 ? row + period : row];
}
PositionalRandom::PositionalRandom(std::int64_t seed, NoiseRandom mode) : mode_(mode) {
    if (mode != NoiseRandom::modern) {
        state_[0] = static_cast<std::uint64_t>(LevelRandom(seed).next_long());
        return;
    }
    auto source = RandomSequence::create(seed, {}, {});
    state_ = split(source);
}

PositionalRandom::PositionalRandom(std::int64_t seed, std::string_view key, NoiseRandom mode) : mode_(mode) {
    if (mode != NoiseRandom::modern) {
        auto stream = legacy_branch(LevelRandom(seed).next_long(), location(key));
        state_[0] = static_cast<std::uint64_t>(stream.next_long());
        return;
    }
    auto source = RandomSequence::create(seed, {}, {});
    auto stream = branch(split(source), location(key));
    state_ = split(stream);
}

double PositionalRandom::column(std::int32_t x, std::int32_t z) const noexcept {
    return sequence(x, 0, z).next_double();
}

float PositionalRandom::sample(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept {
    return sequence(x, y, z).next_float();
}

PositionalRandom::Stream PositionalRandom::sequence(std::int32_t x, std::int32_t y, std::int32_t z) const noexcept {
    Stream result;
    const auto low = state_[0] ^ position(x, y, z);
    if (mode_ != NoiseRandom::modern)
        result.source_.emplace<LevelRandom>(std::bit_cast<std::int64_t>(low));
    else
        result.source_.emplace<RandomSequence>(low, state_[1]);
    return result;
}

float PositionalRandom::Stream::next_float() noexcept {
    return std::visit([](auto& r) { return r.next_float(); }, source_);
}
double PositionalRandom::Stream::next_double() noexcept {
    return std::visit([](auto& r) { return unit_double(r); }, source_);
}
std::int32_t PositionalRandom::Stream::next_int(std::int32_t bound) noexcept {
    return std::visit([bound](auto& r) { return r.next_int(bound); }, source_);
}

std::expected<TerrainNoise, std::string> TerrainNoise::compile(
    std::int64_t seed, std::string_view key, const auth::Json& definition, NoiseRandom mode) {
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

        if (mode == NoiseRandom::nether_climate) {
            // The temperature and humidity streams were distinguished
            // using frozen, vertically constant Nether biome columns.
            if (name == "minecraft:offset") return TerrainNoise{};
            if (name == "minecraft:temperature" || name == "minecraft:vegetation") {
                const auto root = std::bit_cast<std::uint64_t>(seed) + (name == "minecraft:vegetation");
                LevelRandom stream(std::bit_cast<std::int64_t>(root));
                TerrainNoise result;
                result.active_.resize(2);
                auto& coarse = result.active_[0];
                auto& fine = result.active_[1];
                coarse.frequency = 1. / 128.;
                fine.frequency = 1. / 64.;
                coarse.weight = 2. / 3.;
                fine.weight = 1. / 3.;
                result.gain_ = 10. / 9.;
                const auto bank = [&](Lattice& higher, Lattice& lower) {
                    // Six unused octaves, six offset draws and a full
                    // permutation per octave. The finer lattice comes first.
                    for (int i = 0; i < 6 * (6 + 256); ++i) (void)stream.next_int();
                    higher.initialize(stream);
                    lower.initialize(stream);
                };
                bank(fine.left, coarse.left);
                bank(fine.right, coarse.right);
                return result;
            }
        }

        Seed a{}, b{};
        if (mode == NoiseRandom::provider) {
            LevelRandom stream(seed);
            a[0] = static_cast<std::uint64_t>(stream.next_long());
            b[0] = static_cast<std::uint64_t>(stream.next_long());
        } else if (mode != NoiseRandom::modern) {
            auto named = legacy_branch(LevelRandom(seed).next_long(), name);
            a[0] = static_cast<std::uint64_t>(named.next_long());
            b[0] = static_cast<std::uint64_t>(named.next_long());
        } else {
            auto source = RandomSequence::create(seed, {}, {});
            auto named = branch(split(source), name);
            a = split(named);
            b = split(named);
        }
        const auto make = [](auto random) {
            Lattice result;
            result.initialize(random);
            return result;
        };

        const auto octave = [&](Seed base, std::string_view label) {
            if (mode != NoiseRandom::modern)
                return make(legacy_branch(std::bit_cast<std::int64_t>(base[0]), label));
            return make(branch(base, label));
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
            result.active_.push_back({octave(a, label), octave(b, label),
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

template<class Generator>
void TerrainNoise::Lattice::initialize(Generator& random) {
    for (auto& value : offset) value = unit_double(random) * 256.;
    std::iota(permutation.begin(), permutation.end(), 0);
    // The final singleton draw fixes the stream position for the next lattice.
    for (int i = 0; i < 256; ++i)
        std::swap(permutation[i], permutation[i + random.next_int(256 - i)]);
}

namespace {
double wrap(double q) {
    constexpr double period = 0x1p25;
    if (std::abs(q) < 0x1p23) return q; // the multiple is zero
    return q - std::floor(q / period + .5) * period;
}

int whole(double q) {
    const int n = static_cast<int>(q);
    return n - (q < n);
}
} // namespace

// Improved gradient noise at one X and Z. The hashes and the horizontal part of
// the four edges are kept for each lattice layer that the line passes.
void TerrainNoise::Lattice::accumulate(double x, std::span<const double> y, double scale, double z, double step,
                                       double weight, double* sum) const {
    const double px = wrap(x) + offset[0], pz = wrap(z) + offset[2];
    const int ix = whole(px), iz = whole(pz);
    const double u = px - ix, w = pz - iz;
    const double tx = ease(u), tz = ease(w);
    const auto perm = [&](int n) -> int { return permutation[static_cast<std::uint8_t>(n)]; };
    const std::array columns{perm(ix), perm(ix + 1)};

    // By kind, and then west and east: the terms of X and Z.
    std::array<std::array<Pair, 2>, 8> rest;
    for (std::size_t i = 0; i < 2; ++i) {
        const double dx = u - static_cast<double>(i);
        const Pair along{dx, dx}, across{w, w - 1};
        rest[0][i] = along;
        rest[1][i] = -along;
        rest[2][i] = across;
        rest[3][i] = -across;
        rest[4][i] = along + across;
        rest[5][i] = -along + across;
        rest[6][i] = along - across;
        rest[7][i] = -along - across;
    }
    struct Layer {
        int y = std::numeric_limits<int>::min();
        std::array<Pair, 2> fixed;
        std::array<Bits, 2> vertical, sign;
    };
    std::array<Layer, 2> layers;
    const auto layer = [&](int level) -> const Layer& {
        auto& entry = layers[static_cast<unsigned>(level) & 1];
        if (entry.y == level) return entry;
        entry.y = level;
        for (std::size_t i = 0; i < 2; ++i) {
            const int hash = perm(columns[i] + level) + iz;
            const auto& north = directions[perm(hash) & 15];
            const auto& south = directions[perm(hash + 1) & 15];
            entry.fixed[i] = Pair{rest[north.rest][i][0], rest[south.rest][i][1]};
            entry.vertical[i] = Bits{static_cast<std::int64_t>(north.vertical), static_cast<std::int64_t>(south.vertical)};
            entry.sign[i] = Bits{static_cast<std::int64_t>(north.sign), static_cast<std::int64_t>(south.sign)};
        }
        return entry;
    };
    const auto across = [](const Layer& l, double height, double t) {
        const Pair high{height, height};
        const auto slope = [&](std::size_t i) {
            return l.fixed[i] + reinterpret_cast<Pair>((reinterpret_cast<Bits>(high) & l.vertical[i]) ^ l.sign[i]);
        };
        const Pair west = slope(0);
        return west + t * (slope(1) - west);
    };
    for (std::size_t i = 0; i < y.size(); ++i) {
        const double level = y[i] * scale;
        const double py = wrap(level) + offset[1];
        const int iy = whole(py);
        const double v = py - iy;
        // Only the projection is quantized. The interpolation weights still
        // follow the continuous Y coordinate, including below the zero plane.
        double vy = v;
        if (step > 0.) {
            const double offset_y = level >= 0. ? std::min(v, level) : v;
            vy -= std::floor(offset_y / step + 1e-7) * step;
        }
        const Pair lower = across(layer(iy), vy, tx);
        const Pair edges = lower + ease(v) * (across(layer(iy + 1), vy - 1, tx) - lower);
        sum[i] += weight * blend(edges[0], edges[1], tz);
    }
}

// The same at Y=0 for a square. All points in one lattice cell share the eight
// gradients, so a row needs them once for each cell that it crosses. Signs of
// zeros can differ from above, and a sum that starts with zero ignores them.
void TerrainNoise::Lattice::accumulate(std::span<const double, 16> x, std::span<const double, 16> z, double weight,
                                       double* sum) const {
    const auto perm = [&](int n) -> int { return permutation[static_cast<std::uint8_t>(n)]; };
    std::array<double, 16> u, tx;
    std::array<int, 16> cell;
    for (std::size_t i = 0; i < 16; ++i) {
        const double px = wrap(x[i]) + offset[0];
        cell[i] = whole(px);
        u[i] = px - cell[i];
        tx[i] = ease(u[i]);
    }
    const int iy = whole(offset[1]);
    const double v = offset[1] - iy, ty = ease(v);
    for (std::size_t j = 0; j < 16; ++j, sum += 16) {
        const double pz = wrap(z[j]) + offset[2];
        const int iz = whole(pz);
        const double w = pz - iz, tz = ease(w);
        for (std::size_t first = 0, last; first < 16; first = last) {
            last = first + 1;
            while (last < 16 && cell[last] == cell[first]) ++last;
            // By corner, X first, then Y, then Z: the factor of X, the term of
            // Z and the term of Y.
            struct Corner { double x, z, y; };
            std::array<Corner, 8> corners;
            for (int k = 0; k < 8; ++k) {
                const int hash = perm(perm(perm(cell[first] + (k & 1)) + iy + (k >> 1 & 1)) + iz + (k >> 2));
                const auto& axes = slopes[static_cast<std::size_t>(hash & 15)];
                corners[static_cast<std::size_t>(k)] = {axes[0], axes[2] * (k >> 2 ? w - 1 : w), axes[1] * (k >> 1 & 1 ? v - 1 : v)};
            }
            for (std::size_t i = first; i < last; ++i) {
                const double west = u[i], east = u[i] - 1, t = tx[i];
                const auto edge = [&](std::size_t k) {
                    const auto &a = corners[k], &b = corners[k + 1];
                    return blend((a.x * west + a.z) + a.y, (b.x * east + b.z) + b.y, t);
                };
                sum[i] += weight * blend(blend(edge(0), edge(2), ty), blend(edge(4), edge(6), ty), tz);
            }
        }
    }
}

double TerrainNoise::limit() const noexcept {
    double sum{};
    for (const auto& octave : active_) sum += std::abs(octave.weight);
    return gain_ * sum * 3.0001;
}

double TerrainNoise::sample(double x, double y, double z) const {
    double result;
    line(x, {&y, 1}, z, &result);
    return result;
}

void TerrainNoise::line(double x, std::span<const double> y, double z, double* out) const {
    const auto valid = [](double q) { return std::abs(q) <= 0x1p45; };
    if (!valid(x) || !valid(z) || !std::ranges::all_of(y, valid))
        throw std::invalid_argument("noise coordinates out of range");
    // The spatial ratio and gain were fitted to threshold heights from
    // the custom ridge preset. Both banks have independent permutations.
    constexpr double ratio = 337. / 331.;
    constexpr std::size_t most = 64;
    for (; !y.empty(); out += std::min(most, y.size()), y = y.subspan(std::min(most, y.size()))) {
        const auto part = y.first(std::min(most, y.size()));
        std::array<double, most> a, b, stretched;
        for (std::size_t i = 0; i < part.size(); ++i) {
            a[i] = b[i] = 0.;
            stretched[i] = part[i] * ratio;
        }
        const double rx = x * ratio, rz = z * ratio;
        for (const auto& octave : active_) {
            const auto f = octave.frequency;
            octave.left.accumulate(x * f, part, f, z * f, 0., octave.weight, a.data());
            octave.right.accumulate(rx * f, {stretched.data(), part.size()}, f, rz * f, 0., octave.weight, b.data());
        }
        for (std::size_t i = 0; i < part.size(); ++i) out[i] = gain_ * (a[i] + b[i]);
    }
}

void TerrainNoise::sheet(int x, int z, std::span<double, 256> out) const {
    constexpr double ratio = 337. / 331.;
    std::array<double, 256> a{}, b{};
    for (const auto& octave : active_) {
        const auto f = octave.frequency;
        std::array<double, 16> px, pz, rx, rz;
        for (std::size_t i = 0; i < 16; ++i) {
            const double bx = x + static_cast<int>(i), bz = z + static_cast<int>(i);
            px[i] = bx * f;
            pz[i] = bz * f;
            rx[i] = bx * ratio * f;
            rz[i] = bz * ratio * f;
        }
        octave.left.accumulate(px, pz, octave.weight, a.data());
        octave.right.accumulate(rx, rz, octave.weight, b.data());
    }
    for (std::size_t i = 0; i < 256; ++i) out[i] = gain_ * (a[i] + b[i]);
}

BlendedNoise::BlendedNoise(std::int64_t seed, NoiseRandom mode) {
    if (mode != NoiseRandom::modern) {
        LevelRandom field(seed);
        for (auto& lattice : basis_) lattice.initialize(field);
        return;
    }
    auto root = RandomSequence::create(seed, {}, {});
    auto field = branch(split(root), "minecraft:terrain");
    for (auto& lattice : basis_) lattice.initialize(field);
}

namespace {
// The selector varies at a different rate from the two relief fields.
// The spacing of vertical gradient steps follows each field's Y scale.
struct BlendScales {
    double horizontal, vertical, step;
    explicit BlendScales(const BlendedNoise::Parameters& scales)
        : horizontal(684.412 * scales.horizontal), vertical(684.412 * scales.vertical), step(vertical * scales.smear) {}
};
} // namespace

// Octave `first + i` of a bank has the frequency and the inverse of the weight
// 2^-i. The last ones weigh most.
void BlendedNoise::sum(std::size_t start, int first, int last, double x, std::span<const double> y, double z, double spacing,
                       double* value) const {
    std::ranges::fill(value, value + y.size(), 0.);
    double frequency = std::ldexp(1., -first);
    for (int i = first; i < last; ++i) {
        basis_[start + static_cast<std::size_t>(i)].accumulate(x * frequency, y, frequency, z * frequency,
                                                               spacing * frequency, 1. / frequency, value);
        frequency *= .5;
    }
}

void BlendedNoise::estimate(int x, std::span<const double> y, int z, const Parameters& scales, double* low, double* high) const {
    const BlendScales scale(scales);
    const double sx = x * scale.horizontal, sz = z * scale.horizontal;
    constexpr int octaves = 4;
    // What the other octaves can add, and room for another order of the sum.
    constexpr double rest = limit / (1 << octaves) + 1e-9, selector_rest = limit * (256 >> octaves) / 20. + 1e-9;
    std::vector<double> height(y.size()), slow(y.size()), selector(y.size()), relief(y.size());
    for (std::size_t i = 0; i < y.size(); ++i) {
        height[i] = y[i] * scale.vertical;
        slow[i] = height[i] / scales.vertical_divisor;
    }
    sum(32, 8 - octaves, 8, sx / scales.horizontal_divisor, slow, sz / scales.horizontal_divisor,
        scale.step / scales.vertical_divisor, selector.data());
    for (auto& t : selector) t = (t / 10. + 1.) * .5;
    std::ranges::fill_n(low, static_cast<std::ptrdiff_t>(y.size()), std::numeric_limits<double>::infinity());
    std::ranges::fill_n(high, static_cast<std::ptrdiff_t>(y.size()), -std::numeric_limits<double>::infinity());
    for (std::size_t bank = 0; bank < 2; ++bank) {
        const auto reads = [&](double t) { return bank ? t > -selector_rest : t < 1. + selector_rest; };
        if (std::ranges::none_of(selector, reads)) continue;
        sum(bank * 16, 16 - octaves, 16, sx, height, sz, scale.step, relief.data());
        for (std::size_t i = 0; i < y.size(); ++i) {
            if (!reads(selector[i])) continue;
            low[i] = std::min(low[i], relief[i] * 0x1p-16 - rest);
            high[i] = std::max(high[i], relief[i] * 0x1p-16 + rest);
        }
    }
}

void BlendedNoise::line(int x, std::span<const double> y, int z, const Parameters& scales, double* out) const {
    const BlendScales scale(scales);
    const double sx = x * scale.horizontal, sz = z * scale.horizontal;
    constexpr std::size_t most = 64;
    for (; !y.empty(); out += std::min(most, y.size()), y = y.subspan(std::min(most, y.size()))) {
        const auto count = std::min(most, y.size());
        std::array<double, most> height, slow, selector;
        for (std::size_t i = 0; i < count; ++i) {
            height[i] = y[i] * scale.vertical;
            slow[i] = height[i] / scales.vertical_divisor;
        }
        sum(32, 0, 8, sx / scales.horizontal_divisor, {slow.data(), count}, sz / scales.horizontal_divisor,
            scale.step / scales.vertical_divisor, selector.data());
        for (std::size_t i = 0; i < count; ++i) selector[i] = (selector[i] / 10. + 1.) * .5;
        // Outside the transition, only one bank contributes.
        std::array<std::array<double, most>, 2> relief;
        for (std::size_t bank = 0; bank < 2; ++bank) {
            std::array<double, most> wanted, value;
            std::size_t used{};
            const auto reads = [&](std::size_t i) { return bank ? selector[i] > 0. : selector[i] < 1.; };
            for (std::size_t i = 0; i < count; ++i) if (reads(i)) wanted[used++] = height[i];
            if (!used) continue;
            sum(bank * 16, 0, 16, sx, {wanted.data(), used}, sz, scale.step, value.data());
            used = 0;
            for (std::size_t i = 0; i < count; ++i) if (reads(i)) relief[bank][i] = value[used++] * 0x1p-16;
        }
        for (std::size_t i = 0; i < count; ++i) {
            const auto t = selector[i];
            out[i] = t <= 0. ? relief[0][i] : t >= 1. ? relief[1][i] : blend(relief[0][i], relief[1][i], t);
        }
    }
}

} // namespace circuit::server
