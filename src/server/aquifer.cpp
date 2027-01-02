// SPDX-License-Identifier: AGPL-3.0-only
#include "aquifer.hpp"
#include "density_json.hpp"
#include "tile_cache.hpp"
#include <circuit/gameplay/random_sequence.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>

namespace circuit::server {
namespace {
using Cell = AquiferCell;
using Position = contracts::BlockPos;

int floor_div(int a, int b) noexcept { return a / b - (a % b < 0); }

struct Pool {
    int top;
    Cell fluid;
    Cell at(int y) const noexcept { return y < top ? fluid : Cell::air; }
};
struct Site {
    Position pos;
    Pool pool;
};
struct Near {
    const Pool* pool{};
    int squared = std::numeric_limits<int>::max();
};

// A single horizontal chunk uses at most three columns of sites on
// either axis. All arithmetic here is in world coordinates, including
// the site immediately west or north of the origin.
constexpr int spacing = 16, rise = 12, reach = 10, vertical_reach = 9;
constexpr int dry = -32768;

double overlap(int a, int b) noexcept {
    return 1. - std::abs(b - a) / 25.;
}

struct Reservoir {
    const auth::Json& router;
    const SpatialDensity::Definitions& functions;
    const SpatialDensity::Definitions& noises;
    std::int64_t seed;
    contracts::WorldShape shape;
    int width, height;
    NoiseRandom mode;

    SpatialDensity expression(std::string_view key) const {
        auto result = SpatialDensity::compile(density_json::field(router, key), functions, noises, seed, shape, width, height, mode);
        if (!result) throw std::invalid_argument(result.error());
        return std::move(*result);
    }
};
} // namespace

struct Aquifer::Field {
    const contracts::WorldShape shape;
    const PositionalRandom positions;
    const int sea;
    const Cell fluid;
    // By quart column. Neighbouring requests ask for the same heights.
    TileCache<int, 256> ground;
    const SpatialDensity initial, barrier, wetness, spread, heat, erosion, depth;

    Field(const Reservoir& source, int level, bool lava)
        : shape(source.shape), positions(source.seed, "minecraft:aquifer", source.mode), sea(level), fluid(lava ? Cell::lava : Cell::water),
          initial(source.expression("initial_density_without_jaggedness")), barrier(source.expression("barrier")),
          wetness(source.expression("fluid_level_floodedness")), spread(source.expression("fluid_level_spread")),
          heat(source.expression("lava")), erosion(source.expression("erosion")), depth(source.expression("depth")) {}

    Pool global(int y) const noexcept {
        // Selecting a deep reservoir uses the lower of the two levels.
        // Its sites still supply lava up to the fixed deep horizon.
        return y < std::min(sea, -54) ? Pool{-54, Cell::lava} : Pool{sea, fluid};
    }

    // One cache per request. No result can depend on a block or a
    // ticket in a neighbouring chunk. A site is resolved only if at
    // least one non-solid cell needs it.
    struct Column {
        const Field& field;
        const int first_x, first_y, first_z;
        std::vector<std::optional<Site>> sites;
        std::map<std::pair<int, int>, int> heights;
        SpatialDensity::Work scratch;

        Column(const Field& f, contracts::ChunkPos c)
            : field(f), first_x(c.x - 1), first_y(floor_div(f.shape.min_y + 1, rise) - 1),
              first_z(c.z - 1), sites(9 * (floor_div(f.shape.min_y + f.shape.height, rise) + 2 - first_y)) {}

        int preliminary(int x, int z) {
            auto [it, fresh] = heights.try_emplace(std::pair{x & ~3, z & ~3});
            if (fresh) it->second = field.ground.get({x >> 2, z >> 2}, [&] {
                return field.initial.preliminary_height(x, z, scratch).value_or(dry);
            });
            return it->second;
        }

        Pool local(Position p) {
            const auto ocean = field.global(p.y);
            constexpr std::array<std::pair<int, int>, 13> around{{
                {0, 0}, {-2, -1}, {-1, -1}, {0, -1}, {1, -1}, {-3, 0}, {-2, 0},
                {-1, 0}, {1, 0}, {-2, 1}, {-1, 1}, {0, 1}, {1, 1}
            }};
            int roof = std::numeric_limits<int>::max();
            bool underwater = false;
            for (auto [dx, dz] : around) {
                const int ceiling = preliminary(p.x + spacing * dx, p.z + spacing * dz);
                const int surface = ceiling + 8;
                const bool center = dx == 0 && dz == 0;
                if (center && p.y - rise > surface) return ocean;
                const bool near = p.y + rise > surface;
                if (near || center) {
                    const auto layer = field.global(surface);
                    if (layer.at(surface) != Cell::air) {
                        if (near) return layer;
                        underwater = true;
                    }
                }
                roof = std::min(roof, ceiling);
            }
            const auto sample = [&](const SpatialDensity& fn) { return fn.point(p.x, p.y, p.z, scratch); };
            if (sample(field.erosion) < -.225 && sample(field.depth) > .9) return {dry, ocean.fluid};
            const double shore = underwater ? std::clamp(1. - (roof + 8 - p.y) / 64., 0., 1.) : 0.;
            const auto amount = std::clamp(sample(field.wetness), -1., 1.);
            int top = dry;
            if (amount > .8 - 1.1 * shore) {
                top = ocean.top;
            } else if (amount > .4 - 1.2 * shore) {
                const int band = floor_div(p.y, 40);
                const auto noise = field.spread.point(floor_div(p.x, 16), band, floor_div(p.z, 16), scratch);
                const auto steps = std::clamp(std::floor(noise * 10. / 3.), -65536., 65536.);
                top = std::min(roof, band * 40 + 20 + static_cast<int>(steps) * 3);
            }
            Cell fill = ocean.fluid;
            if (top != dry && top <= -10 && fill != Cell::lava) {
                const auto heat = field.heat.point(floor_div(p.x, 64), floor_div(p.y, 40), floor_div(p.z, 64), scratch);
                if (std::abs(heat) > .3) fill = Cell::lava;
            }
            return {top, fill};
        }

        const Site& site(int x, int y, int z) {
            const int key = (y - first_y) * 9 + (z - first_z) * 3 + (x - first_x);
            auto& entry = sites[key];
            if (!entry) {
                auto rng = field.positions.sequence(x, y, z);
                const Position p{x * spacing + rng.next_int(reach), y * rise + rng.next_int(vertical_reach),
                                 z * spacing + rng.next_int(reach)};
                entry.emplace(Site{p, local(p)});
            }
            return *entry;
        }

        std::array<Near, 3> closest(Position p) {
            std::array<Near, 3> result{};
            const int west = floor_div(p.x - reach / 2, spacing);
            const int low = floor_div(p.y + 1, rise) - 1;
            const int north = floor_div(p.z - reach / 2, spacing);
            for (int x = west; x <= west + 1; ++x)
                for (int y = low; y <= low + 2; ++y)
                    for (int z = north; z <= north + 1; ++z) {
                        const auto& current = site(x, y, z);
                        const int dx = p.x - current.pos.x, dy = p.y - current.pos.y, dz = p.z - current.pos.z;
                        Near candidate{&current.pool, dx * dx + dy * dy + dz * dz};
                        // Later sites win a distance tie. Never ask a hash
                        // table for a tie break at a column boundary.
                        for (auto& next : result)
                            if (candidate.squared <= next.squared) std::swap(candidate, next);
                    }
            return result;
        }

        Cell resolve(Position pos, double density) {
            if (density > 0.) return Cell::solid;
            const int y = pos.y;
            if (field.global(y).at(y) == Cell::lava) return Cell::lava;
            const auto [a, b, c] = closest(pos);
            const auto liquid = a.pool->at(y);
            const double common = overlap(a.squared, b.squared);
            if (common <= 0. || (liquid == Cell::water && field.global(y - 1).at(y - 1) == Cell::lava))
                return liquid;
            std::optional<double> rock;
            const auto closed = [&](const Pool& left, const Pool& right, double weight) {
                if (weight <= 0.) return false;
                const auto u = left.at(y), v = right.at(y);
                if (u != v && u != Cell::air && v != Cell::air) return density + weight * 2. > 0.;
                if (left.top == right.top) return false;
                const auto center = (left.top + right.top) * .5;
                const auto offset = y + .5 - center;
                auto margin = .5 * std::abs(left.top - right.top) - std::abs(offset);
                double resistance;
                if (offset > 0.) resistance = margin / (margin > 0. ? 1.5 : 2.5);
                else {
                    margin += 3.;
                    resistance = margin / (margin > 0. ? 3. : 10.);
                }
                if (std::abs(resistance) <= 2.) {
                    if (!rock) rock = field.barrier.point(pos.x, y, pos.z, scratch);
                    resistance += *rock;
                }
                return density + weight * (2. * resistance) > 0.;
            };
            if (closed(*a.pool, *b.pool, common) ||
                closed(*a.pool, *c.pool, common * overlap(a.squared, c.squared)) ||
                closed(*b.pool, *c.pool, common * overlap(b.squared, c.squared))) return Cell::solid;
            return liquid;
        }
    };
};

Aquifer::Aquifer(const auth::Json& router, const SpatialDensity::Definitions& functions,
                 const SpatialDensity::Definitions& noises, std::int64_t seed,
                 contracts::WorldShape shape, int width, int height, int sea, bool lava, NoiseRandom mode)
    : field_(std::make_shared<const Field>(Reservoir{router, functions, noises, seed, shape, width, height, mode}, sea, lava)) {}

std::function<bool(contracts::BlockPos)> Aquifer::contact_probe(contracts::ChunkPos pos) const {
    constexpr int limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("aquifer contact outside the overworld border");
    return [owner = field_, pos, sites = Field::Column(*field_, pos)](contracts::BlockPos p) mutable {
        if (contracts::chunk_of(p) != pos || !owner->shape.contains_y(p.y))
            throw std::out_of_range("aquifer contact outside the requested column");
        const auto near = sites.closest(p);
        // The observed spill band extends through a squared-distance
        // difference of 44. Resolve it from the sites, never load order.
        return near[1].squared - near[0].squared <= 44;
    };
}

std::function<AquiferCell(contracts::BlockPos)> Aquifer::cavity_probe(contracts::ChunkPos pos) const {
    constexpr int limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("carved column outside the world border");
    return [owner = field_, pos, sites = Field::Column(*field_, pos)](contracts::BlockPos p) mutable {
        if (contracts::chunk_of(p) != pos || !owner->shape.contains_y(p.y))
            throw std::out_of_range("carved cell outside the requested column");
        return sites.resolve(p, 0.);
    };
}

Aquifer::Cells Aquifer::fill(contracts::ChunkPos pos, std::span<const double> density) const {
    constexpr int limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("aquifer outside the overworld border");
    if (density.size() != static_cast<std::size_t>(field_->shape.height) * 256)
        throw std::invalid_argument("wrong aquifer density sample count");
    Field::Column samples(*field_, pos);
    const auto base = contracts::chunk_origin(pos, field_->shape.min_y);
    Cells result(density.size());
    for (std::size_t i = 0; i < density.size(); ++i) {
        if (!std::isfinite(density[i])) throw std::invalid_argument("non-finite aquifer density");
        const auto at = static_cast<int>(i);
        result[i] = samples.resolve({base.x + at % 16, base.y + at / 256, base.z + at / 16 % 16}, density[i]);
    }
    return result;
}

} // namespace circuit::server
