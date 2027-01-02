// SPDX-License-Identifier: AGPL-3.0-only
#include "aquifer.hpp"
#include "density_json.hpp"
#include "tile_cache.hpp"
#include <circuit/gameplay/random_sequence.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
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
    bool operator==(const Pool&) const = default;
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
    // Neighbouring requests ask for the same heights, by quart column, and
    // for the same sites, each in a block of eight by eight for its column.
    TileCache<int, 256> ground;
    TileCache<Site, 256> resolved;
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

    // Cut a column where the closest sites change.
    template<class Visit>
    void boxes(contracts::ChunkPos pos, Visit&& visit) const {
        const auto base = contracts::chunk_origin(pos, shape.min_y);
        const int top = base.y + shape.height;
        for (int y = base.y; y < top;) {
            const int next = std::min(top, (floor_div(y + 1, rise) + 1) * rise - 1);
            for (const auto& [z, south] : {std::pair{0, reach / 2}, std::pair{reach / 2, 16}})
                for (const auto& [x, east] : {std::pair{0, reach / 2}, std::pair{reach / 2, 16}})
                    visit(Position{base.x + x, y, base.z + z}, Position{base.x + east, next, base.z + south});
            y = next;
        }
    }

    // One cache per request. No result can depend on a block or a
    // ticket in a neighbouring chunk. A site is resolved only if at
    // least one non-solid cell needs it.
    struct Column {
        const Field& field;
        const int first_x, first_y, first_z;
        std::vector<std::optional<Site>> sites;
        // The blocks over which `fill` found a cell that may hold a pool,
        // between the heights that begin at this one.
        std::optional<int> layer;
        std::array<std::uint8_t, 256> any{};
        struct Scratch {
            SpatialDensity::Work initial, barrier, wetness, spread, heat, erosion, depth;
        } scratch;

        Column(const Field& f, contracts::ChunkPos c)
            : field(f), first_x(c.x - 1), first_y(floor_div(f.shape.min_y + 1, rise) - 1),
              first_z(c.z - 1), sites(9 * (floor_div(f.shape.min_y + f.shape.height, rise) + 2 - first_y)) {}

        int preliminary(int x, int z) {
            return field.ground.get({x >> 2, z >> 2}, [&] {
                return field.initial.preliminary_height(x, z, scratch.initial).value_or(dry);
            });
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
            const auto sample = [&](const SpatialDensity& fn, SpatialDensity::Work& work) { return fn.point(p.x, p.y, p.z, work); };
            if (sample(field.erosion, scratch.erosion) < -.225 && sample(field.depth, scratch.depth) > .9) return {dry, ocean.fluid};
            const double shore = underwater ? std::clamp(1. - (roof + 8 - p.y) / 64., 0., 1.) : 0.;
            const auto amount = std::clamp(sample(field.wetness, scratch.wetness), -1., 1.);
            int top = dry;
            if (amount > .8 - 1.1 * shore) {
                top = ocean.top;
            } else if (amount > .4 - 1.2 * shore) {
                const int band = floor_div(p.y, 40);
                const auto noise = field.spread.point(floor_div(p.x, 16), band, floor_div(p.z, 16), scratch.spread);
                const auto steps = std::clamp(std::floor(noise * 10. / 3.), -65536., 65536.);
                top = std::min(roof, band * 40 + 20 + static_cast<int>(steps) * 3);
            }
            Cell fill = ocean.fluid;
            if (top != dry && top <= -10 && fill != Cell::lava) {
                const auto heat = field.heat.point(floor_div(p.x, 64), floor_div(p.y, 40), floor_div(p.z, 64), scratch.heat);
                if (std::abs(heat) > .3) fill = Cell::lava;
            }
            return {top, fill};
        }

        const Site& site(int x, int y, int z) {
            const int key = (y - first_y) * 9 + (z - first_z) * 3 + (x - first_x);
            auto& entry = sites[key];
            if (!entry) entry = field.resolved.get({x * 8 + (y - first_y) % 8, z * 8 + (y - first_y) / 8}, [&] {
                auto rng = field.positions.sequence(x, y, z);
                const Position p{x * spacing + rng.next_int(reach), y * rise + rng.next_int(vertical_reach),
                                 z * spacing + rng.next_int(reach)};
                return Site{p, local(p)};
            });
            return *entry;
        }

        // The twelve sites around a box of cells that all look at the same
        // ones, in the order that decides an equal distance.
        struct Box {
            int west, low, north;
            explicit Box(Position p)
                : west(floor_div(p.x - reach / 2, spacing)), low(floor_div(p.y + 1, rise) - 1),
                  north(floor_div(p.z - reach / 2, spacing)) {}
        };
        std::array<const Site*, 12> around(const Box& box) {
            std::array<const Site*, 12> result;
            std::size_t i{};
            for (int x = box.west; x <= box.west + 1; ++x)
                for (int y = box.low; y <= box.low + 2; ++y)
                    for (int z = box.north; z <= box.north + 1; ++z) result[i++] = &site(x, y, z);
            return result;
        }

        // Whether the same pool lies behind every wall of a box.
        static bool calm(const std::array<const Site*, 12>& sites) {
            return std::ranges::all_of(sites, [&](const Site* s) { return s->pool == sites[0]->pool; });
        }

        std::array<Near, 3> closest(Position p) {
            std::array<Near, 3> result{};
            for (const auto* current : around(Box(p))) {
                const int dx = p.x - current->pos.x, dy = p.y - current->pos.y, dz = p.z - current->pos.z;
                Near candidate{&current->pool, dx * dx + dy * dy + dz * dz};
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
            return resolve(pos, density, closest(pos));
        }

        // An open cell above the deep lava between its three closest sites.
        Cell resolve(Position pos, double density, const std::array<Near, 3>& near) {
            const auto& [a, b, c] = near;
            const int y = pos.y;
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
                    if (!rock) rock = field.barrier.point(pos.x, y, pos.z, scratch.barrier);
                    resistance += *rock;
                }
                return density + weight * (2. * resistance) > 0.;
            };
            if (closed(*a.pool, *b.pool, common) ||
                closed(*a.pool, *c.pool, common * overlap(a.squared, c.squared)) ||
                closed(*b.pool, *c.pool, common * overlap(b.squared, c.squared))) return Cell::solid;
            return liquid;
        }

        // Resolve the cells of one box in this column. `ground` and `out`
        // hold the whole column, bottom first with X varying fastest. The boxes
        // come layer by layer.
        void fill(Position low, Position high, const Solids& ground, std::span<Cell> out) {
            const auto index = [&](int x, int y, int z) {
                return static_cast<std::size_t>(((y - field.shape.min_y) * 16 + (z & 15)) * 16 + (x & 15));
            };
            const auto open = [&](int y) { return field.global(y).at(y) != Cell::lava; };
            if (!layer || *layer != low.y) {
                // Four boxes side by side share their levels.
                layer = low.y;
                any = {};
                for (int y = low.y; y < high.y; ++y) {
                    const auto* solid = ground.solid.data() + index(0, y, 0);
                    auto* cells = out.data() + index(0, y, 0);
                    for (std::size_t i = 0; i < any.size(); ++i) cells[i] = solid[i] ? Cell::solid : Cell::lava;
                    if (open(y)) for (std::size_t i = 0; i < any.size(); ++i) any[i] |= static_cast<std::uint8_t>(solid[i] == 0);
                }
            }
            bool some = false;
            for (int z = low.z; z < high.z; ++z) for (int x = low.x; x < high.x; ++x) some |= any[index(x, field.shape.min_y, z)] != 0;
            if (!some) return;
            const auto sites = around(Box(low));
            if (calm(sites)) {
                // No pressure between equal pools, whichever sites are close.
                for (int y = low.y; y < high.y; ++y) {
                    if (!open(y)) continue;
                    const auto cell = sites[0]->pool.at(y);
                    for (int z = low.z; z < high.z; ++z) for (int x = low.x; x < high.x; ++x)
                        if (const auto i = index(x, y, z); out[i] != Cell::solid) out[i] = cell;
                }
                return;
            }
            // Rank the sites of each cell by distance, the later one first at
            // equal distance: one small number holds both, since no squared
            // distance in a box reaches 2048.
            using Ranks = std::array<std::int16_t, 16>;
            static_assert(rise <= 16);
            for (int z = low.z; z < high.z; ++z) for (int x = low.x; x < high.x; ++x) {
                if (!any[index(x, field.shape.min_y, z)]) continue;
                Ranks first, second, third;
                first.fill(std::numeric_limits<std::int16_t>::max());
                second = third = first;
                for (std::size_t i = 0; i < sites.size(); ++i) {
                    const auto& at = sites[i]->pos;
                    const int dx = x - at.x, dz = z - at.z;
                    const auto level = static_cast<std::int16_t>(dx * dx + dz * dz);
                    const auto below = static_cast<std::int16_t>(low.y - at.y);
                    const auto order = static_cast<std::int16_t>(sites.size() - 1 - i);
                    for (std::size_t k = 0; k < first.size(); ++k) {
                        const auto dy = static_cast<std::int16_t>(below + static_cast<std::int16_t>(k));
                        auto rank = static_cast<std::int16_t>((level + dy * dy) * 16 + order);
                        const auto one = std::min(first[k], rank);
                        rank = std::max(first[k], rank);
                        const auto two = std::min(second[k], rank);
                        rank = std::max(second[k], rank);
                        first[k] = one;
                        second[k] = two;
                        third[k] = std::min(third[k], rank);
                    }
                }
                for (int y = low.y; y < high.y; ++y) {
                    const auto i = index(x, y, z);
                    if (out[i] == Cell::solid || !open(y)) continue;
                    const auto near = [&](const Ranks& ranks) {
                        const int rank = ranks[static_cast<std::size_t>(y - low.y)];
                        return Near{&sites[sites.size() - 1 - static_cast<std::size_t>(rank % 16)]->pool, rank / 16};
                    };
                    out[i] = resolve({x, y, z}, ground.density[i], {near(first), near(second), near(third)});
                }
            }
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

Aquifer::Cells Aquifer::fill(contracts::ChunkPos pos, const Solids& ground) const {
    constexpr int limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("aquifer outside the overworld border");
    if (ground.solid.size() != static_cast<std::size_t>(field_->shape.height) * 256)
        throw std::invalid_argument("wrong aquifer density sample count");
    Field::Column samples(*field_, pos);
    Cells result(ground.solid.size());
    field_->boxes(pos, [&](Position low, Position high) { samples.fill(low, high, ground, result); });
    return result;
}

TileLevels Aquifer::pressure(contracts::ChunkPos pos) const {
    constexpr int limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("aquifer outside the overworld border");
    Field::Column samples(*field_, pos);
    TileLevels result{};
    field_->boxes(pos, [&](Position low, Position high) {
        if (samples.calm(samples.around(Field::Column::Box(low)))) return;
        const auto levels = LevelMask::range(low.y - field_->shape.min_y, high.y - field_->shape.min_y);
        for (int z = (low.z & 15) / 4; z <= ((high.z - 1) & 15) / 4; ++z)
            for (int x = (low.x & 15) / 4; x <= ((high.x - 1) & 15) / 4; ++x) result[static_cast<std::size_t>(z * 4 + x)] |= levels;
    });
    return result;
}

Ground survey_ground(const SpatialDensity& field, const std::optional<Aquifer>& aquifer, contracts::ChunkPos pos) {
    Ground result{field.ground(pos, aquifer ? aquifer->pressure(pos) : TileLevels{}), {}};
    if (aquifer) result.local = aquifer->fill(pos, result.solids);
    return result;
}

} // namespace circuit::server
