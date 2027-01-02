// SPDX-License-Identifier: AGPL-3.0-only
#include "ore_deposits.hpp"
#include "biome_source.hpp"
#include "biome_zoom.hpp"
#include <circuit/gameplay/decoration_random.hpp>
#include <circuit/gameplay/sky.hpp>
#include <algorithm>
#include <bitset>
#include <cmath>
#include <numbers>
#include <optional>
#include <unordered_map>

namespace circuit::server {
namespace {
using gameplay::RandomSequence;
using gameplay::Terrain;
using gameplay::decoration::draw;

int height(RandomSequence& sequence, const OreDeposit& deposit) noexcept {
    if (deposit.fixed) return deposit.low;
    const auto range = deposit.high - deposit.low;
    if (deposit.plateau < 0 || deposit.plateau >= range)
        return deposit.low + static_cast<int>(draw(sequence, range + 1));
    const auto side = (range - deposit.plateau) / 2;
    const auto first = draw(sequence, range - side + 1);
    return deposit.low + static_cast<int>(first + draw(sequence, side + 1));
}

template<class Visit>
void scatter(RandomSequence& sequence, int x, int y, int z, int size, Visit visit) {
    const auto count = static_cast<int>(draw(sequence, size + 1));
    for (int i = 0; i < count; ++i) {
        const auto spread = static_cast<float>(std::min(i, 7));
        const auto offset = [&]() {
            const float first = sequence.next_float();
            return static_cast<int>(std::floor((first - sequence.next_float()) * spread + .5f));
        };
        const int dx = offset();
        const int dy = offset();
        const int dz = offset();
        visit(x + dx, y + dy, z + dz);
    }
}

struct Sphere {
    double x, y, z, radius;
};

// Every sphere is drawn before testing any block. Enumerate block centres
// in the union once, including the portions outside the requested column.
template<class Visit>
void cluster(RandomSequence& sequence, int x, int y, int z, int size, Visit visit, const OreGround& ground = {}) {
    constexpr float pi = std::numbers::pi_v<float>;
    const float angle = sequence.next_float() * pi;
    const float scale = static_cast<float>(size) * .125f;
    const double dx = std::sin(static_cast<double>(angle)) * scale;
    const double dz = std::cos(static_cast<double>(angle)) * scale;
    const int start = y - 2 + static_cast<int>(draw(sequence, 3));
    const int finish = y - 2 + static_cast<int>(draw(sequence, 3));
    if (ground) {
        // The box around every sphere the vein could draw.
        const int radius = static_cast<int>(std::ceil((static_cast<float>(size) / 16.f * 2.f + 1.f) / 2.f));
        if (!ground(static_cast<int>(std::ceil(scale)) + radius, y - 2 - radius)) return;
    }
    std::array<Sphere, 64> spheres;
    for (int i = 0; i < size; ++i) {
        const float t = static_cast<float>(i) / static_cast<float>(size);
        const auto high = sequence.next_long() >> 38;
        const auto low = sequence.next_long() >> 37;
        const double unit = static_cast<double>((high << 27) + low) * 0x1p-53;
        const double width = (1.f + gameplay::table_sin(t * pi)) * unit * size / 16.;
        spheres[i] = {x + dx - 2. * dx * t, start + static_cast<double>(t) * (finish - start),
                      z + dz - 2. * dz * t, .5 * (1. + width)};
    }
    // Eliminate contained spheres before walking the union. There is
    // no replacement draw for blocks covered only by a discarded sphere.
    for (int i = 0; i < size; ++i) {
        auto& a = spheres[i];
        if (a.radius <= 0.) continue;
        for (int j = i + 1; j < size; ++j) {
            auto& b = spheres[j];
            if (b.radius <= 0.) continue;
            const auto sq = [](double d) { return d * d; };
            if (sq(a.radius - b.radius) <= sq(a.x - b.x) + sq(a.y - b.y) + sq(a.z - b.z)) continue;
            if (a.radius < b.radius) {
                a.radius = 0.;
                break;
            }
            b.radius = 0.;
        }
    }
    // Size <= 64 gives at most 8 blocks from the origin to the axis and
    // a radius <= 4.5. The vertical endpoints lie between y-2 and y.
    std::bitset<28 * 16 * 28> seen;
    for (int i = 0; i < size; ++i) {
        const auto& s = spheres[i];
        if (s.radius == 0.) continue;
        const auto lo = [r = s.radius](double v) { return static_cast<int>(std::floor(v - r)); };
        const auto hi = [r = s.radius](double v) { return static_cast<int>(std::floor(v + r)); };
        // The squared distances along each axis, for the block centres there.
        struct Axis {
            int low, high;
            std::array<double, 12> squares;
        };
        const auto axis = [&](double centre) {
            Axis result{lo(centre), hi(centre), {}};
            for (int v = result.low; v <= result.high; ++v) {
                const double d = (v + .5 - centre) / s.radius;
                result.squares[static_cast<std::size_t>(v - result.low)] = d * d;
            }
            return result;
        };
        const auto ax = axis(s.x), ay = axis(s.y), az = axis(s.z);
        for (int a = ax.low; a <= ax.high; ++a) {
            const double xx = ax.squares[static_cast<std::size_t>(a - ax.low)];
            if (xx >= 1.) continue;
            for (int b = ay.low; b <= ay.high; ++b) {
                const double xy = xx + ay.squares[static_cast<std::size_t>(b - ay.low)];
                if (xy >= 1.) continue;
                for (int c = az.low; c <= az.high; ++c) {
                    if (xy + az.squares[static_cast<std::size_t>(c - az.low)] >= 1.) continue;
                    const auto index = static_cast<std::size_t>(((c - z + 14) * 16 + b - y + 8) * 28 + a - x + 14);
                    if (seen.test(index)) continue;
                    seen.set(index);
                    visit(a, b, c);
                }
            }
        }
    }
}

constexpr int limit = contracts::world_border / 16;
constexpr bool inside(contracts::ChunkPos pos) noexcept {
    return pos.x >= -limit && pos.x < limit && pos.z >= -limit && pos.z < limit;
}

// Substrate snapshots belong to this request. They never include writes
// from a resident column. Only exposure checks and probabilistic rejection
// need the unmodified surroundings of a proposal.
struct Window {
    const Terrain::Sample& sample;
    contracts::WorldShape shape;
    contracts::ChunkPos pos;
    std::uint8_t cave_air;
    // The target, an overlapping origin, that origin's earlier
    // neighbours, then their projection and one block for exposure.
    static constexpr int radius = 3;
    static constexpr int width = 2 * radius + 1;
    static constexpr int margin = 16 * radius;
    static constexpr int span = 16 * width;
    static constexpr int centre = width * width / 2;
    std::array<Terrain::Cells, width * width> cells{};

    [[nodiscard]] bool contains(int x, int z) const { return x >= 0 && z >= 0 && x < 16 && z < 16; }
    [[nodiscard]] int key(int x, int y, int z) const {
        return ((y - shape.min_y) * span + z + margin) * span + x + margin;
    }
    [[nodiscard]] int offset(int x, int y, int z) const {
        return 256 * (y - shape.min_y) + 16 * ((z + margin) % 16) + (x + margin) % 16;
    }
    [[nodiscard]] Terrain::MaterialId at(int x, int y, int z) {
        if (!shape.contains_y(y)) return 0;
        const int a = (x + margin) / 16;
        const int b = (z + margin) / 16;
        auto& column = cells.at(width * b + a);
        if (column.empty()) {
            const contracts::ChunkPos p{pos.x + a - radius, pos.z + b - radius};
            if (!inside(p)) return 0;
            column = sample(p);
        }
        return column[offset(x, y, z)];
    }
    [[nodiscard]] bool exposed(int x, int y, int z) {
        const auto air = [this](Terrain::MaterialId id) { return !id || id == cave_air; };
        return air(at(x - 1, y, z)) || air(at(x + 1, y, z)) || air(at(x, y - 1, z)) ||
               air(at(x, y + 1, z)) || air(at(x, y, z - 1)) || air(at(x, y, z + 1));
    }
};

// A placement without a biome modifier can start anywhere in a source
// column if its feature occurs in the source's surrounding biome palette.
// Keep the membership cache local to this request, including replay sources.
struct Sources {
    using Slots = std::bitset<256>;
    const BiomeMap& map;
    contracts::ChunkPos centre;
    static constexpr int extent = Window::radius, width = Window::width;
    std::array<std::optional<Slots>, width * width> slots{};

    bool includes(int x, int z, const Slots& eligible) {
        for (int dz = z - 1; dz <= z + 1; ++dz) {
            for (int dx = x - 1; dx <= x + 1; ++dx) {
                const contracts::ChunkPos p{centre.x + dx, centre.z + dz};
                if (!inside(p)) continue;
                auto& list = slots.at((dz + extent) * width + dx + extent);
                if (!list) {
                    list.emplace();
                    for (auto id : map.field->column(p)) list->set(id);
                }
                if ((*list & eligible).any()) return true;
            }
        }
        return false;
    }
};

struct Underground {
    Terrain::Sample sample;
    contracts::WorldShape shape;
    std::uint64_t seed;
    std::array<std::uint64_t, 2> weights;
    std::vector<OreDeposit> deposits;
    BiomeMap biomes;
    std::int64_t hashed_seed;
    std::uint8_t cave_air;

    Terrain::Cells operator()(contracts::ChunkPos pos) const {
        Window base{sample, shape, pos, cave_air};
        auto result = sample(pos);
        // Rejecting an exposed cell probabilistically consumes a draw on
        // matching targets only. Replay complete attempts in that case.
        const bool replay = std::ranges::any_of(deposits, [](const auto& d) {
            return d.discard > 0.f && d.discard < 1.f;
        });
        if (replay || std::ranges::any_of(deposits, [](const auto& d) { return d.discard > 0.f; }))
            base.cells[Window::centre] = result;
        std::unordered_map<int, Terrain::MaterialId> local;
        Sources sources{biomes, pos};
        const auto propose = [&](int dx, int dz, bool emit) {
            const contracts::ChunkPos origin{pos.x + dx, pos.z + dz};
            if (!inside(origin)) return;
            gameplay::BiomeField::Cells window;

            for (unsigned i = 0; i < deposits.size(); ++i) {
                const auto& deposit = deposits[i];
                const bool restricted = deposit.eligible.any();
                if (restricted && !deposit.biome_filter && !sources.includes(dx, dz, deposit.eligible)) continue;
                auto stream = gameplay::decoration::stream(seed, weights, origin.x, origin.z, 6, i);
                const auto visit = [&](int x, int y, int z) {
                    if (!shape.contains_y(y)) return;
                    const bool here = base.contains(x, z);
                    if (!here && !replay) return;
                    const int key = base.key(x, y, z);
                    const int index = base.offset(x, y, z);
                    if (replay) {
                        const auto found = local.find(key);
                        const auto before = found == local.end() ? base.at(x, y, z) : found->second;
                        const auto next = deposit.replace[before];
                        if (next == 0) return;
                        if (deposit.discard > 0.f && (deposit.discard >= 1.f || stream.next_float() < deposit.discard)
                            && base.exposed(x, y, z)) return;
                        local[key] = next;
                        if (emit && here && result[index] == before) result[index] = next;
                    } else {
                        const auto next = deposit.replace[result[index]];
                        if (next && (!deposit.discard || !base.exposed(x, y, z))) result[index] = next;
                    }
                };
                for (int j = 0; j < deposit.count; ++j) {
                    if (deposit.rarity && stream.next_float() >= deposit.rarity) continue;
                    const int x = 16 * dx + (deposit.square ? static_cast<int>(draw(stream, 16)) : 0);
                    const int z = 16 * dz + (deposit.square ? static_cast<int>(draw(stream, 16)) : 0);
                    const int y = height(stream, deposit);
                    if (restricted && deposit.biome_filter) {
                        if (window.empty()) window = biomes.window(origin);
                        const auto slot = block_biome(origin, shape, hashed_seed, window, x - 16 * dx, y, z - 16 * dz);
                        if (!deposit.eligible.test(slot)) continue;
                    }
                    if (deposit.scattered) scatter(stream, x, y, z, deposit.size, visit);
                    else cluster(stream, x, y, z, deposit.size, visit);
                }
            }
        };
        for (int z = -1; z <= 1; ++z) for (int x = -1; x <= 1; ++x) {
            if (replay) {
                // Define the lead-in relative to each source, never the
                // column that requested it. Both sides of a seam replay
                // the same proposals even if the other side was evicted.
                local.clear();
                for (int i = x - 1; i <= x + 1; ++i) propose(i, z - 1, false);
                propose(x - 1, z, false);
            }
            propose(x, z, true);
        }
        return result;
    }
};

} // namespace

void deposit_shape(gameplay::RandomSequence& source, contracts::BlockPos p, int size, bool scattered,
                   const std::function<void(int, int, int)>& visit, const OreGround& ground) {
    if (size < 0 || size > 64) throw std::invalid_argument("invalid ore size");
    if (scattered) scatter(source, p.x, p.y, p.z, size, visit);
    else cluster(source, p.x, p.y, p.z, size, visit, ground);
}

gameplay::Terrain::Sample place_ores(gameplay::Terrain::Sample substrate, contracts::WorldShape shape,
                                     std::uint64_t seed, std::vector<OreDeposit> deposits, const BiomeMap& biomes,
                                     std::uint8_t cave_air) {
    if (deposits.empty()) return substrate;
    return Underground{std::move(substrate), shape, seed, gameplay::decoration::weights(seed),
                       std::move(deposits), biomes, hashed_world_seed(seed), cave_air};
}

} // namespace circuit::server
