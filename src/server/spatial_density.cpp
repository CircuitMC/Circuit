// SPDX-License-Identifier: AGPL-3.0-only
#include "spatial_density.hpp"
#include "density_json.hpp"
#include "density_lines.hpp"
#include <circuit/protocol/codec.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <utility>

namespace circuit::server {
namespace {
using namespace density_json;
using density::Curve;
using density::Op;
using density::Step;

std::string key_of(const Json& value) {
    if (value.kind() != Kind::string) unsupported("resource identifier");
    const auto& id = value.as_string();
    if (id.size() > 256 || !protocol::valid_identifier(id) || id.front() == ':') unsupported("identifier");
    const auto key = id.contains(':') ? id : "minecraft:" + id;
    auto path = std::string_view(key).substr(key.find(':') + 1);
    for (;;) {
        const auto sep = path.find('/');
        const auto part = path.substr(0, sep);
        if (part.empty() || part == "." || part == "..") unsupported("path");
        if (sep == path.npos) return key;
        path.remove_prefix(sep + 1);
    }
}

} // namespace

struct SpatialDensity::Plan : density::Graph {
    struct Builder;
    density::Seams seams;

    Plan(contracts::WorldShape s, int w, int h) : Graph{s, w, h} {}

    // Number the interpolated fields that a block reads. The argument of a
    // field is evaluated at the corners of the noise cells only, where the
    // interpolation is the identity, and that of a flat cache in its own tile.
    void schedule() {
        std::vector<bool> block(steps.size());
        block[root] = true;
        for (int i = root; i >= 0; --i) {
            auto& step = steps[i];
            if (!block[i] || step.op == Op::flat) continue;
            if (step.op == Op::grid) {
                if (grids.size() == 16) unsupported("too many interpolated fields");
                step.resource = static_cast<int>(grids.size());
                grids.push_back(i);
                continue;
            }
            for (const int input : {step.a, step.b, step.c}) if (input >= 0) block[input] = true;
            if (step.op == Op::spline)
                for (const auto& point : curves[step.resource].points) block[point.ordinate] = true;
        }
    }

    // Preserve an absent distant island value through its enclosing
    // arithmetic. Convert to an empty density only at the sampling edge,
    // so a positive Y offset cannot create stone in the gap.
    double resolved(double density) const noexcept {
        return islands && std::isnan(density) ? -1. : density;
    }

    // Evaluate a column and a margin around it, one column of noise cells after
    // the other. survey(field, cells, corner) looks at the bounds of the cells
    // and returns those that need values; emit(corner, cells, base, values) gets
    // the boxes of some of these, where the first one would be that of the cell
    // `base`. A corner is relative to the column.
    template<int stride, int margin = 0, class Survey, class Emit>
    void evaluate(contracts::ChunkPos pos, Survey&& survey, Emit&& emit) const {
        constexpr auto limit = contracts::world_border / 16;
        if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
            throw std::out_of_range("density column outside world bounds");
        const auto origin = contracts::chunk_origin(pos, shape.min_y);
        // Interpolation corners must remain on the original global grid.
        // Round the window out to whole noise cells before sampling.
        density::Field field(*this, 16 + 2 * (margin ? width : 0), stride);
        field.share_islands();
        field.share_corners(seams);
        auto cells = field.cell_line();
        auto boxes = field.box_line(cells);
        const int first = -((margin + width - 1) / width) * width;
        for (int z = first; z < 16 + margin; z += width) for (int x = first; x < 16 + margin; x += width) {
            cells.move(origin.x + x, origin.y, origin.z + z);
            field.sharpen(density::Precision::corners);
            const contracts::ChunkPos corner{x, z};
            const auto wanted = survey(field, cells, corner);
            if (!wanted.any()) continue;
            for (int base = 0; base < shape.height / height; base += density::Field::group) {
                auto part = density::Mask::range(base, base + density::Field::group);
                part &= wanted;
                if (!part.any()) continue;
                boxes.move(origin.x + x, origin.y + base * height, origin.z + z);
                emit(corner, part, base, boxes.need(root, part.from(base)));
            }
        }
        field.leave_corners();
    }

    template<int stride, int margin = 0>
    std::vector<double> whole(contracts::ChunkPos pos) const {
        constexpr int side = (16 + 2 * margin) / stride;
        std::vector<double> out(static_cast<std::size_t>(side * side * (shape.height / stride)));
        evaluate<stride, margin>(pos, [&](auto&&...) { return density::Mask::range(0, shape.height / height); },
            [&](contracts::ChunkPos corner, const density::Mask& part, int base, const double* values) {
                const int box = width / stride, left = (corner.x + margin) / stride, back = (corner.z + margin) / stride;
                part.each([&](int cell) {
                    const int rise = height / stride;
                    const auto* from = values + (cell - base) * rise * box * box;
                    for (int y = cell * rise; y < (cell + 1) * rise; ++y) for (int z = 0; z < box; ++z) for (int x = 0; x < box; ++x) {
                        const double value = *from++;
                        if (left + x < 0 || left + x >= side || back + z < 0 || back + z >= side) continue;
                        out[static_cast<std::size_t>((y * side + back + z) * side + left + x)] = resolved(value);
                    }
                });
            });
        return out;
    }

    // Write the boxes of a column at the stride of a block.
    void spread(contracts::ChunkPos corner, const density::Mask& cells, int base, const double* values, std::span<double> out) const {
        cells.each([&](int cell) {
            const auto* from = values + (cell - base) * height * width * width;
            for (int y = cell * height; y < (cell + 1) * height; ++y) for (int z = corner.z; z < corner.z + width; ++z, from += width)
                std::copy_n(from, width, out.data() + (y * 16 + z) * 16 + corner.x);
        });
    }

    // The same for the sign of the values, with the values of the marked cells.
    void spread(contracts::ChunkPos corner, const density::Mask& cells, int base, const density::Mask& marked, const double* values, Solids& out) const {
        double bad{};
        cells.each([&](int cell) {
            const auto* from = values + (cell - base) * height * width * width;
            const bool keep = marked.test(cell);
            for (int y = cell * height; y < (cell + 1) * height; ++y) for (int z = corner.z; z < corner.z + width; ++z, from += width) {
                const auto at = static_cast<std::size_t>((y * 16 + z) * 16 + corner.x);
                for (int x = 0; x < width; ++x) {
                    out.solid[at + static_cast<std::size_t>(x)] = from[x] > 0.;
                    // Zero unless a value is not finite.
                    bad += from[x] - from[x];
                }
                if (keep) std::copy_n(from, width, out.density.get() + at);
            }
            out.measured += static_cast<std::size_t>(height * width * width);
        });
        if (bad != 0.) throw std::invalid_argument("non-finite ground density");
    }

    // The noise cells of a whole column that are solid, and those that are open,
    // as far as the depth under the ground tells without any noise along Y.
    std::pair<density::Mask, density::Mask> layers(density::Field& field, contracts::ChunkPos pos) const {
        if (grids.empty()) return {};
        constexpr int deep = 16;
        const auto origin = contracts::chunk_origin(pos, shape.min_y);
        auto hull = field.hull_line(deep);
        auto line = field.layer_line(hull, deep);
        hull.move(origin.x, origin.y, origin.z);
        line.move(origin.x, origin.y, origin.z);
        const auto all = density::Mask::range(0, shape.height / deep);
        const auto at = line.bounds(root, all);
        const auto cells = [&](auto&& chosen) {
            density::Mask result;
            all.where(chosen).runs([&](int first, int last) { result |= density::Mask::range(first * deep / height, last * deep / height); });
            return result;
        };
        return {cells([&](int i) { return at.low[i] > 0.; }), cells([&](int i) { return at.high[i] <= 0.; })};
    }

    // Find in one column of noise cells those whose bounds tell solid from
    // open, and write that for all their blocks. Spend more noise only on the
    // cells that are still uncertain. Return the cells that need a value for
    // each block, and in `marked` those where `exact` asks for it.
    density::Mask settle(density::Field& field, density::Line& column, contracts::ChunkPos corner, const TileLevels& exact,
                     const std::pair<density::Mask, density::Mask>& known, density::Mask& marked, Solids& out) const {
        marked = {};
        for (int z = corner.z; z < corner.z + width; z += 4) for (int x = corner.x; x < corner.x + width; x += 4)
            exact[static_cast<std::size_t>(z + x / 4)].runs([&](int first, int last) {
                marked |= density::Mask::range(first / height, (last - 1) / height + 1);
            });
        const auto fill = [&](int cell) {
            for (int y = cell * height; y < (cell + 1) * height; ++y) for (int z = corner.z; z < corner.z + width; ++z)
                std::fill_n(out.solid.data() + (y * 16 + z) * 16 + corner.x, width, std::uint8_t{1});
        };
        known.first.each(fill);
        auto rest = density::Mask::range(0, shape.height / height).without(known.first).without(known.second);
        auto open = known.second;
        open &= marked;
        using enum density::Precision;
        for (const auto precision : {estimates, corners}) {
            if (!rest.any()) break;
            field.sharpen(precision);
            const auto at = column.bounds(root, rest);
            const auto solid = rest.where([&](int cell) { return at.low[cell] > 0.; });
            const auto left = rest.without(solid).where([&](int cell) { return at.high[cell] > 0.; });
            rest.without(left).each([&](int cell) {
                const bool full = solid.test(cell);
                if (!full && marked.test(cell)) open.set(cell);
                if (full) fill(cell);
            });
            rest = left;
        }
        field.sharpen(corners);
        return rest |= open;
    }
};

struct SpatialDensity::Plan::Builder {
    Plan& plan;
    const Definitions& functions;
    const Definitions& resources;
    std::int64_t seed;
    NoiseRandom random;
    std::map<std::string, int> references{}, fields{};
    std::map<std::uint64_t, int> literals{};
    std::size_t remaining{2048}, bytes{2 * 1024 * 1024};

    Json parse(const Definitions& defs, const std::string& key) {
        const auto entry = defs.find(key);
        if (entry == defs.end() || entry->second.size() > bytes) unsupported("unavailable or oversized resource");
        bytes -= entry->second.size();
        auto value = Json::parse(entry->second);
        if (!value) unsupported("invalid density resource");
        return std::move(*value);
    }

    int noise(const Json& obj) {
        const auto key = key_of(obj);
        auto [it, fresh] = fields.try_emplace(key, static_cast<int>(plan.noises.size()));
        if (fresh) {
            if (plan.noises.size() >= 32) unsupported("noise count");
            auto entry = TerrainNoise::compile(seed, key, parse(resources, key), random);
            if (!entry) throw std::invalid_argument(entry.error());
            plan.noises.push_back(std::move(*entry));
        }
        return it->second;
    }

    // The range of every result, for operands that an evaluation may skip.
    std::pair<double, double> interval(const Step& step) const {
        const auto a = step.a < 0 ? Step{} : plan.steps[step.a], b = step.b < 0 ? Step{} : plan.steps[step.b];
        switch (step.op) {
        case Op::value: return {step.low, step.low};
        case Op::clamp: return {std::clamp(a.least, step.low, step.high), std::clamp(a.most, step.low, step.high)};
        case Op::choice: {
            const auto& c = plan.steps[step.c];
            return {std::min(b.least, c.least), std::max(b.most, c.most)};
        }
        case Op::add: return {a.least + b.least, a.most + b.most};
        case Op::multiply: {
            const auto [low, high] = std::minmax({a.least * b.least, a.least * b.most, a.most * b.least, a.most * b.most});
            return {low, high};
        }
        case Op::minimum: return {std::min(a.least, b.least), std::min(a.most, b.most)};
        case Op::maximum: return {std::max(a.least, b.least), std::max(a.most, b.most)};
        case Op::abs: return {std::max({0., a.least, -a.most}), std::max(std::abs(a.least), std::abs(a.most))};
        case Op::half: return {a.least < 0. ? a.least * .5 : a.least, a.most < 0. ? a.most * .5 : a.most};
        case Op::quarter: return {a.least < 0. ? a.least * .25 : a.least, a.most < 0. ? a.most * .25 : a.most};
        case Op::flat: return {a.least, a.most};
        case Op::grid: {
            // An interpolated value can pass its corners by a rounding.
            const double margin = step.bound * 1e-9;
            return {a.least - margin, a.most + margin};
        }
        case Op::blended: return {-BlendedNoise::limit, BlendedNoise::limit};
        case Op::noise:
        case Op::shifted: return {-plan.noises[step.resource].limit(), plan.noises[step.resource].limit()};
        case Op::offset:
        case Op::offset_a:
        case Op::offset_b: return {-4. * plan.noises[step.resource].limit(), 4. * plan.noises[step.resource].limit()};
        case Op::rarity_one: return {0., 2. * plan.noises[step.resource].limit()};
        case Op::rarity_two: return {0., 3. * plan.noises[step.resource].limit()};
        case Op::gradient: {
            // The sum at the end point can pass the value above it by a rounding.
            const auto [low, high] = std::minmax({step.low, step.high, step.low + (step.high - step.low)});
            return {low, high};
        }
        default: return {-step.bound, step.bound};
        }
    }

    int emit(Step step) {
        // Large spline tables often reuse the same ordinates. Preserve
        // signed zero and compare only after any conversion to float.
        if (step.op == Op::value) {
            const auto [it, fresh] = literals.try_emplace(std::bit_cast<std::uint64_t>(step.low),
                                                          static_cast<int>(plan.steps.size()));
            if (!fresh) return it->second;
        }
        // Reject unsafe combinations before any chunk is requested.
        // The bounds also keep all shifted coordinates in sampling range.
        if (!(step.bound <= 1e10) || plan.steps.size() >= 512) unsupported("density range or size");
        for (int index : {step.a, step.b, step.c}) {
            if (index < 0) continue;
            const auto& input = plan.steps[index];
            if (step.op != Op::flat && !input.constant_y) step.constant_y = false;
            step.gap |= input.gap;
            step.effort = std::min(step.effort + input.effort, 1 << 20);
        }
        step.effort += step.op == Op::blended ? 40 : step.resource >= 0 && step.op != Op::spline ? 16 : 0;
        std::tie(step.least, step.most) = interval(step);
        plan.steps.push_back(step);
        return static_cast<int>(plan.steps.size()) - 1;
    }

    int spline(const Json& node, int depth) {
        if (depth >= 64 || !remaining) unsupported("spline size or depth");
        --remaining;
        if (node.kind() == Kind::number) {
            const auto value = node.as_number();
            if (!(std::abs(value) <= 1e6)) unsupported("spline constant");
            const double rounded = static_cast<float>(value);
            return emit({.op = Op::value, .low = rounded, .bound = std::abs(rounded)});
        }
        if (node.kind() != Kind::object || node.members().size() != 2) unsupported("spline");
        const auto& points = field(node, "points");
        if (points.kind() != Kind::array || points.items().empty() || points.items().size() > remaining)
            unsupported("spline points");
        Step step{.op = Op::spline, .a = expression(field(node, "coordinate"), depth + 1)};
        Curve curve;
        curve.points.reserve(points.items().size());
        double max_value{}, max_slope{};
        double distance = plan.steps[step.a].bound;
        for (const auto& item : points.items()) {
            if (item.kind() != Kind::object || item.members().size() != 3) unsupported("spline point");
            const auto x = static_cast<float>(number(item, "location", -1e6, 1e6));
            const auto slope = static_cast<float>(number(item, "derivative", -1e6, 1e6));
            if (!curve.points.empty() && x <= curve.points.back().location) unsupported("spline point order");
            const int index = spline(field(item, "value"), depth + 1);
            curve.points.push_back({x, slope, index});
            const auto& value = plan.steps[index];
            step.constant_y &= value.constant_y;
            step.gap |= value.gap;
            step.effort += value.effort;
            max_value = std::max(max_value, value.bound);
            max_slope = std::max(max_slope, std::abs(double(slope)));
            distance = std::max(distance, std::abs(double(x)));
        }
        // The chord weights sum to one, and the magnitudes of the
        // two slope weights sum to t*(1-t). Also cover linear tails
        // and leave headroom for float arithmetic before a noise shift.
        step.bound = (max_value + 2. * distance * max_slope) * 1.00001;
        step.resource = static_cast<int>(plan.curves.size());
        plan.curves.push_back(std::move(curve));
        return emit(step);
    }

    int expression(const Json& obj, int depth = 0) {
        if (depth >= 64 || !remaining) unsupported("expression size or depth");
        --remaining;
        if (obj.kind() == Kind::number) {
            const double n = obj.as_number();
            if (!(std::abs(n) <= 1e6)) unsupported("constant");
            return emit({.op = Op::value, .low = n, .bound = std::abs(n)});
        }
        if (obj.kind() == Kind::string) {
            const auto key = key_of(obj);
            auto [it, fresh] = references.try_emplace(key, -1);
            if (fresh) it->second = expression(parse(functions, key), depth + 1);
            if (it->second < 0) unsupported("cyclic density reference");
            return it->second;
        }
        if (obj.kind() != Kind::object || obj.members().size() > 7) unsupported("density expression");
        const auto kind = key_of(field(obj, "type"));
        const auto size = [&](std::size_t expected) {
            if (obj.members().size() != expected) unsupported("density fields");
        };
        const auto scalar = [&](std::string_view k) { return number(obj, k, -1e6, 1e6); };
        const auto input = [&](std::string_view k) { return expression(field(obj, k), depth + 1); };
        const auto limit = [&](int k) { return plan.steps[k].bound; };
        Step step;
        if (kind == "minecraft:spline") {
            size(2);
            return spline(field(obj, "spline"), depth + 1);
        }
        // The pack reader rejects old blending data and structure terrain.
        if (kind == "minecraft:blend_alpha" || kind == "minecraft:blend_offset" || kind == "minecraft:beardifier") {
            size(1);
            const double value = kind == "minecraft:blend_alpha" ? 1. : 0.;
            return emit({.op = Op::value, .low = value, .bound = value});
        }
        if (kind == "minecraft:constant") {
            size(2);
            const auto n = scalar("argument");
            return emit({.op = Op::value, .low = n, .bound = std::abs(n)});
        }
        if (kind == "minecraft:y_clamped_gradient") {
            size(5);
            step.op = Op::gradient;
            step.from = integer(obj, "from_y", -4064, 4062);
            step.to = integer(obj, "to_y", -4064, 4062);
            if (step.to <= step.from) unsupported("gradient range");
            step.low = scalar("from_value");
            step.high = scalar("to_value");
            step.bound = std::max(std::abs(step.low), std::abs(step.high));
            step.constant_y = false;
            return emit(step);
        }
        if (kind == "minecraft:end_islands") {
            size(1);
            if (!plan.islands) plan.islands = std::make_unique<IslandDensity>(seed);
            return emit({.op = Op::islands, .bound = .84375, .gap = true, .effort = 32});
        }
        if (kind == "minecraft:old_blended_noise") {
            size(6);
            const BlendedNoise::Parameters scales{
                number(obj, "xz_scale", .001, 1000.), number(obj, "y_scale", .001, 1000.),
                number(obj, "xz_factor", .001, 1000.), number(obj, "y_factor", .001, 1000.),
                number(obj, "smear_scale_multiplier", 1., 8.)};
            if (!plan.terrain) plan.terrain = std::make_unique<BlendedNoise>(seed, random);
            step.op = Op::blended;
            step.resource = static_cast<int>(plan.blends.size());
            plan.blends.push_back(scales);
            step.bound = 3.;
            step.constant_y = false;
            return emit(step);
        }
        if (kind == "minecraft:weird_scaled_sampler") {
            size(4);
            const auto& mapper = text(obj, "rarity_value_mapper");
            if (mapper == "type_1") step.op = Op::rarity_one;
            else if (mapper == "type_2") step.op = Op::rarity_two;
            else unsupported("rarity mapper");
            step.a = input("input");
            step.resource = noise(field(obj, "noise"));
            step.bound = 128. * (step.op == Op::rarity_one ? 2. : 3.);
            step.constant_y = false;
            return emit(step);
        }
        if (kind == "minecraft:noise" || kind == "minecraft:shifted_noise") {
            const bool shifted = kind == "minecraft:shifted_noise";
            size(shifted ? 7 : 4);
            step.op = shifted ? Op::shifted : Op::noise;
            step.resource = noise(field(obj, "noise"));
            // Noise coordinates are wrapped inside every octave before flooring.
            // High frequencies occur in narrow density transitions.
            step.low = scalar("xz_scale");
            step.high = scalar("y_scale");
            if (shifted) {
                step.a = input("shift_x");
                step.b = input("shift_y");
                step.c = input("shift_z");
            }
            // A corner projection has magnitude at most two. The two
            // convex octave sums use amplitudes of at most sixteen.
            step.bound = 128.;
            step.constant_y = step.high == 0.;
            return emit(step);
        }
        if (kind == "minecraft:shift" || kind == "minecraft:shift_a" || kind == "minecraft:shift_b") {
            size(2);
            step.op = kind == "minecraft:shift" ? Op::offset : kind == "minecraft:shift_a" ? Op::offset_a : Op::offset_b;
            step.resource = noise(field(obj, "argument"));
            step.bound = 512.;
            step.constant_y = step.op != Op::offset;
            return emit(step);
        }
        if (kind == "minecraft:range_choice") {
            size(6);
            step.op = Op::choice;
            step.a = input("input");
            step.low = scalar("min_inclusive");
            step.high = scalar("max_exclusive");
            if (step.low > step.high) unsupported("choice range");
            step.b = input("when_in_range");
            step.c = input("when_out_of_range");
            step.bound = std::max(limit(step.b), limit(step.c));
            return emit(step);
        }
        if (kind == "minecraft:clamp") {
            size(4);
            step.op = Op::clamp;
            step.a = input("input");
            step.low = scalar("min");
            step.high = scalar("max");
            if (step.low > step.high) unsupported("clamp range");
            step.bound = std::max(std::abs(step.low), std::abs(step.high));
            return emit(step);
        }
        if (kind == "minecraft:add" || kind == "minecraft:mul" || kind == "minecraft:min" || kind == "minecraft:max") {
            size(3);
            step.a = input("argument1");
            step.b = input("argument2");
            const auto a = limit(step.a), b = limit(step.b);
            if (kind == "minecraft:add") {
                step.op = Op::add;
                step.bound = a + b;
            } else if (kind == "minecraft:mul") {
                step.op = Op::multiply;
                step.bound = a * b;
            } else {
                step.op = kind == "minecraft:min" ? Op::minimum : Op::maximum;
                step.bound = std::max(a, b);
            }
            return emit(step);
        }
        size(2);
        step.a = input("argument");
        step.bound = limit(step.a);
        if (kind == "minecraft:blend_density") return step.a;
        if (kind == "minecraft:cache_once" || kind == "minecraft:cache_all_in_cell" ||
            kind == "minecraft:cache_2d") {
            if (kind == "minecraft:cache_2d" && !plan.steps[step.a].constant_y)
                unsupported("vertical input to a horizontal cache");
            return step.a;
        }
        if (kind == "minecraft:flat_cache") step.op = Op::flat;
        else if (kind == "minecraft:interpolated") step.op = Op::grid;
        else if (kind == "minecraft:abs") step.op = Op::abs;
        else if (kind == "minecraft:half_negative") step.op = Op::half;
        else if (kind == "minecraft:quarter_negative") step.op = Op::quarter;
        else if (kind == "minecraft:squeeze") {
            step.op = Op::squeeze;
            step.bound = .5;
        } else if (kind == "minecraft:square") {
            step.op = Op::square;
            step.bound *= step.bound;
        } else if (kind == "minecraft:cube") {
            step.op = Op::cube;
            step.bound = step.bound * step.bound * step.bound;
        } else unsupported("unsupported spatial function");
        return emit(step);
    }
};

std::expected<SpatialDensity, std::string> SpatialDensity::compile(
    const auth::Json& expression, const Definitions& functions, const Definitions& noises,
    std::int64_t seed, contracts::WorldShape shape, int cell_width, int cell_height, NoiseRandom mode) {
    try {
        if (cell_width < 4 || cell_width > 16 || 16 % cell_width ||
            cell_height < 4 || cell_height > 16 || cell_height % 4 ||
            shape.height < 16 || shape.height > 384 || shape.height % 16 ||
            shape.min_y < -2048 || shape.min_y > 2048 || shape.min_y % 16 ||
            shape.height % cell_height || shape.min_y % cell_height)
            unsupported("spatial cell dimensions");
        auto plan = std::make_shared<Plan>(shape, cell_width, cell_height);
        Plan::Builder compiler{*plan, functions, noises, seed, mode};
        plan->root = compiler.expression(expression);
        plan->schedule();
        return SpatialDensity{std::move(plan)};
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

bool finite(std::span<const double> samples) noexcept {
    // The difference of a number with itself is zero unless it is not finite.
    std::array<double, 4> sum{};
    std::size_t i{};
    for (; i + 4 <= samples.size(); i += 4)
        for (std::size_t k = 0; k < 4; ++k) sum[k] += samples[i + k] - samples[i + k];
    for (; i < samples.size(); ++i) sum[0] += samples[i] - samples[i];
    return sum[0] + sum[1] + sum[2] + sum[3] == 0.;
}

bool SpatialDensity::direct_quart() const noexcept { return plan_->grids.empty(); }

bool SpatialDensity::constant_y() const noexcept { return plan_->steps[plan_->root].constant_y; }

bool SpatialDensity::uses_noise() const noexcept {
    return plan_->terrain || plan_->islands || !plan_->noises.empty();
}

// A single point, and the column of noise cell heights above one.
struct SpatialDensity::Work::Lines {
    std::shared_ptr<const Plan> plan;
    density::Field field;
    density::Line point, column;

    explicit Lines(std::shared_ptr<const Plan> p)
        : plan(std::move(p)), field(*plan, 0, 1), point(field, density::Line::Kind::point, 1, 1),
          column(field, density::Line::Kind::point, plan->shape.height / plan->height + 1, plan->height) {}
};

SpatialDensity::Work::Work() = default;
SpatialDensity::Work::~Work() = default;
SpatialDensity::Work::Work(Work&&) noexcept = default;
SpatialDensity::Work& SpatialDensity::Work::operator=(Work&&) noexcept = default;
// Scratch holds no state: a copy starts empty.
SpatialDensity::Work::Work(const Work&) {}
SpatialDensity::Work& SpatialDensity::Work::operator=(const Work&) { return *this; }

SpatialDensity::Work::Lines& SpatialDensity::Work::of(const std::shared_ptr<const Plan>& plan) {
    if (!lines_ || lines_->plan != plan) lines_ = std::make_unique<Lines>(plan);
    return *lines_;
}

double SpatialDensity::point(int x, int y, int z, Work& work) const {
    // External samplers query the function directly, outside a noise
    // interpolation cell. A flat cache still belongs to its 4x4 tile.
    auto& line = work.of(plan_).point;
    line.move(x, y, z);
    const auto result = plan_->resolved(line.need(plan_->root, density::Mask::range(0, 1))[0]);
    if (!std::isfinite(result)) throw std::invalid_argument("non-finite point density");
    return result;
}

std::optional<int> SpatialDensity::preliminary_height(int x, int z, Work& work) const {
    const int bottom = plan_->shape.min_y;
    auto& line = work.of(plan_).column;
    line.move(x & ~3, bottom, z & ~3);
    // Search from the top, a few noise cells at a time.
    for (int end = plan_->shape.height / plan_->height + 1; end > 0; end -= 8) {
        const int first = std::max(end - 8, 0);
        const auto* values = line.need(plan_->root, density::Mask::range(first, end));
        for (int i = end - 1; i >= first; --i) if (values[i] > 25. / 64.) return bottom + i * plan_->height;
    }
    return {};
}

PreliminarySurface SpatialDensity::preliminary_surface(contracts::ChunkPos pos) const {
    constexpr auto limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("preliminary column outside world bounds");
    const auto origin = contracts::chunk_origin(pos, plan_->shape.min_y);
    PreliminarySurface levels{};
    Work work;
    // Each corner is shared with three other chunks.
    for (int corner = 0; corner < 4; ++corner)
        levels[static_cast<std::size_t>(corner)] =
            preliminary_height(origin.x + (corner % 2) * 16, origin.z + (corner / 2) * 16, work);
    return levels;
}

std::vector<double> SpatialDensity::column(contracts::ChunkPos pos) const {
    return plan_->whole<1>(pos);
}

Solids::Solids(std::span<const double> column) : solid(column.size()), density(std::make_unique_for_overwrite<double[]>(column.size())),
                                                measured(column.size()) {
    if (!finite(column)) throw std::invalid_argument("non-finite density");
    std::ranges::transform(column, solid.begin(), [](double value) { return value > 0.; });
    std::ranges::copy(column, density.get());
}

Solids SpatialDensity::ground(contracts::ChunkPos pos, const TileLevels& exact) const {
    if (plan_->steps[plan_->root].gap) return column(pos);
    Solids out(static_cast<std::size_t>(plan_->shape.height) * 256);
    if (std::ranges::any_of(exact, [](const LevelMask& levels) { return levels.any(); }))
        out.density = std::make_unique_for_overwrite<double[]>(out.solid.size());
    density::Mask marked;
    std::optional<std::pair<density::Mask, density::Mask>> known;
    plan_->evaluate<1>(pos,
        [&](auto& field, auto& cells, contracts::ChunkPos corner) {
            if (!known) known = plan_->layers(field, pos);
            return plan_->settle(field, cells, corner, exact, *known, marked, out);
        },
        [&](contracts::ChunkPos corner, const density::Mask& cells, int base, const double* values) { plan_->spread(corner, cells, base, marked, values, out); });
    return out;
}

std::unique_ptr<double[]> SpatialDensity::sparse(contracts::ChunkPos pos, const BlockLevels& wanted, double low, double high) const {
    const auto size = static_cast<std::size_t>(plan_->shape.height) * 256;
    auto out = std::make_unique_for_overwrite<double[]>(size);
    const auto& plan = *plan_;
    // An absent island has a density that no bounds tell.
    if (plan.steps[plan.root].gap && !plan.grids.empty()) {
        std::ranges::copy(column(pos), out.get());
        return out;
    }
    if (plan.grids.empty()) {
        // Every block stands for itself.
        density::Field field(plan, 0, 1);
        density::Line line(field, density::Line::Kind::point, density::Mask::capacity, 1);
        const auto origin = contracts::chunk_origin(pos, plan.shape.min_y);
        for (std::size_t i = 0; i < wanted.size(); ++i) {
            if (!wanted[i].any()) continue;
            for (int base = 0; base < plan.shape.height; base += density::Mask::capacity) {
                density::Mask part;
                wanted[i].runs([&](int first, int last) { part |= density::Mask::range(first - base, last - base); });
                if (!part.any()) continue;
                line.move(origin.x + static_cast<int>(i % 16), origin.y + base, origin.z + static_cast<int>(i / 16));
                const auto* values = line.need(plan.root, part);
                part.each([&](int y) { out[static_cast<std::size_t>(base + y) * 256 + i] = plan.resolved(values[y]); });
            }
        }
        return out;
    }
    plan.evaluate<1>(pos, [&](auto&, auto& cells, contracts::ChunkPos corner) {
        density::Mask any;
        for (int z = corner.z; z < corner.z + plan.width; ++z) for (int x = corner.x; x < corner.x + plan.width; ++x)
            wanted[static_cast<std::size_t>(z * 16 + x)].runs([&](int first, int last) {
                any |= density::Mask::range(first / plan.height, (last - 1) / plan.height + 1);
            });
        if (!any.any()) return any;
        const auto at = cells.bounds(plan.root, any);
        const auto needed = any.where([&](int cell) { return !(at.low[cell] >= low && at.high[cell] <= high); });
        any.without(needed).each([&](int cell) {
            for (int y = cell * plan.height; y < (cell + 1) * plan.height; ++y) for (int z = corner.z; z < corner.z + plan.width; ++z)
                std::fill_n(out.get() + (y * 16 + z) * 16 + corner.x, plan.width, 0.);
        });
        return needed;
    }, [&](contracts::ChunkPos corner, const density::Mask& cells, int base, const double* values) { plan.spread(corner, cells, base, values, {out.get(), size}); });
    return out;
}

std::vector<double> SpatialDensity::quart_column(contracts::ChunkPos pos) const {
    return plan_->whole<4>(pos);
}

std::vector<double> SpatialDensity::quart_window(contracts::ChunkPos pos) const {
    return plan_->whole<4, 4>(pos);
}

} // namespace circuit::server
