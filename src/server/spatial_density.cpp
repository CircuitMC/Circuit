// SPDX-License-Identifier: AGPL-3.0-only
#include "spatial_density.hpp"
#include "density_json.hpp"
#include "island_density.hpp"
#include "terrain_noise.hpp"
#include <circuit/protocol/codec.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace circuit::server {
namespace {
using namespace density_json;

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

double interpolate(double a, double b, double t) {
    return a + t * (b - a);
}

enum class Op {
    value, gradient, blended, islands, noise, rarity_one, rarity_two, shifted, offset, offset_a, offset_b, grid, flat, clamp, choice, spline,
    add, multiply, minimum, maximum, abs, square, cube, half, quarter, squeeze
};

// The input selects a scale, including the lower endpoint of
// each band. The noise still varies with Y for a constant selector.
double rarity(Op op, double selector) noexcept {
    if (op == Op::rarity_one) {
        if (selector < -.5) return .75;
        if (selector < 0.) return 1.;
        if (selector < .5) return 1.5;
        return 2.;
    }
    if (selector < -.75) return .5;
    if (selector < -.5) return .75;
    if (selector < .5) return 1.;
    if (selector < .75) return 2.;
    return 3.;
}

struct Step {
    Op op{};
    int a{-1}, b{-1}, c{-1}, resource{-1};
    double low{}, high{}, from{}, to{}, bound{};
    bool constant_y{true};
};

// Ordinates are registers: a control point may itself be a curve of
// another field. Keeping them in the plan also bounds evaluation work.
struct Point {
    float location, slope;
    int ordinate;
};

struct Curve {
    std::vector<Point> points;

    double sample(float x, const std::vector<double>& values) const {
        const auto at = [&](const Point& p) { return static_cast<float>(values[p.ordinate]); };
        const auto extend = [&](const Point& p) {
            return p.slope == 0.f ? at(p) : at(p) + (x - p.location) * p.slope;
        };
        if (x < points.front().location) return extend(points.front());
        if (x >= points.back().location) return extend(points.back());
        const auto next = std::ranges::upper_bound(points, x, {}, &Point::location);
        const Point& left = next[-1];
        const Point& right = *next;
        const float width = right.location - left.location;
        const float t = (x - left.location) / width;
        const float a = at(left), b = at(right);
        // Cubic Hermite interpolation as a line plus a correction
        // vanishing at both endpoints. Slopes are per coordinate unit.
        const float chord = b - a;
        const float rise = left.slope * width - chord;
        const float fall = chord - right.slope * width;
        return (a + t * chord) + t * (1.f - t) * (rise + t * (fall - rise));
    }
};

struct Position {
    int x, y, z;
};

// Grid storage includes the shared far edge in each direction. Coordinates
// are local only in this index. The noise itself uses absolute coordinates.
struct Grid {
    int width, height, nx, ny;
    std::vector<double> points;

    Grid(int w, int h, int size_y, int side) : width(w), height(h), nx(side / w + 1), ny(size_y / h + 1) {
        points.resize(nx * nx * ny);
    }

    int index(int x, int y, int z) const { return (z * nx + x) * ny + y; }

    double at(int x, int y, int z) const {
        const int start = index(x / width, y / height, z / width);
        const double fy = (y % height) / static_cast<double>(height);
        const double fx = (x % width) / static_cast<double>(width);
        const auto edge = [&](int i) { return interpolate(points[i], points[i + 1], fy); };
        const auto face = [&](int i) { return interpolate(edge(i), edge(i + ny), fx); };
        return interpolate(face(start), face(start + nx * ny), (z % width) / static_cast<double>(width));
    }
};
} // namespace

struct SpatialDensity::Plan {
    struct Builder;
    contracts::WorldShape shape;
    int width, height;
    std::vector<Step> steps;
    std::vector<TerrainNoise> noises;
    std::unique_ptr<BlendedNoise> terrain;
    std::unique_ptr<IslandDensity> islands;
    std::vector<BlendedNoise::Parameters> blends;
    std::vector<Curve> curves;
    std::vector<int> corners, blocks, grids, plane, tiles;
    int root{};

    Plan(contracts::WorldShape s, int w, int h) : shape(s), width(w), height(h) {}

    // Collect dependencies iteratively in reverse topological order. A
    // block reads an interpolated node from its grid. At grid points the
    // interpolation is the identity, even if another grid is nested in it.
    void schedule() {
        std::vector<bool> knot(steps.size()), block(steps.size()), flat(steps.size());
        block[root] = true;
        for (int i = root; i >= 0; --i) {
            auto& step = steps[i];
            if (step.op == Op::flat && (block[i] || knot[i])) {
                // Both consumers will read the same precomputed tile. The
                // argument may also be reached directly in either pass.
                tiles.push_back(i);
                flat[i] = true;
                block[i] = knot[i] = false;
            }
            const bool boundary = block[i] && step.op == Op::grid;
            if (boundary) {
                if (grids.size() == 16) unsupported("too many interpolated fields");
                step.resource = static_cast<int>(grids.size());
                grids.push_back(i);
                knot[i] = true;
            }
            const auto mark = [&](int input) {
                if (input < 0) return;
                if (flat[i]) flat[input] = true;
                if (knot[i]) knot[input] = true;
                if (block[i] && !boundary) block[input] = true;
            };
            for (int input : {step.a, step.b, step.c}) mark(input);
            if (step.op == Op::spline)
                for (const auto& point : curves[step.resource].points) mark(point.ordinate);
        }
        for (int i = 0; i <= root; ++i) {
            if (flat[i]) plane.push_back(i);
            if (knot[i]) corners.push_back(i);
            if (block[i]) blocks.push_back(i);
        }
    }

    // Preserve an absent distant island value through its enclosing
    // arithmetic. Convert to an empty density only at the sampling edge,
    // so a positive Y offset cannot create stone in the gap.
    double resolved(double density) const noexcept {
        return islands && std::isnan(density) ? -1. : density;
    }

    double value(const Step& e, Position p, const std::vector<double>& r, IslandDensity::Window* window = nullptr) const {
        switch (e.op) {
        case Op::value: return e.low;
        case Op::gradient:
            if (p.y < e.from) return e.low;
            if (p.y > e.to) return e.high;
            return interpolate(e.low, e.high, (p.y - e.from) / (e.to - e.from));
        case Op::islands:
            return window ? window->sample(*islands, p.x, p.z) : islands->sample(p.x, p.z);
        case Op::blended: return terrain->sample(p.x, p.y, p.z, blends[e.resource]);
        case Op::noise: return noises[e.resource].sample(p.x * e.low, p.y * e.high, p.z * e.low);
        case Op::rarity_one:
        case Op::rarity_two: {
            const auto scale = rarity(e.op, r[e.a]);
            const auto value = noises[e.resource].sample(p.x / scale, p.y / scale, p.z / scale);
            return std::abs(value) * scale;
        }
        case Op::shifted:
            // An island gap is never a noise coordinate.
            if (std::isnan(r[e.a]) || std::isnan(r[e.b]) || std::isnan(r[e.c])) return r[e.a] + r[e.b] + r[e.c];
            return noises[e.resource].sample(p.x * e.low + r[e.a], p.y * e.high + r[e.b], p.z * e.low + r[e.c]);
        case Op::offset: return 4. * noises[e.resource].sample(p.x * .25, p.y * .25, p.z * .25);
        case Op::offset_a: return 4. * noises[e.resource].sample(p.x * .25, 0., p.z * .25);
        case Op::offset_b: return 4. * noises[e.resource].sample(p.z * .25, p.x * .25, 0.);
        case Op::flat:
        case Op::grid: return r[e.a];
        case Op::spline:
            if (std::isnan(r[e.a])) return r[e.a];
            return curves[e.resource].sample(static_cast<float>(r[e.a]), r);
        case Op::clamp: return std::clamp(r[e.a], e.low, e.high);
        case Op::choice: return r[e.a] >= e.low && r[e.a] < e.high ? r[e.b] : r[e.c];
        case Op::add: return r[e.a] + r[e.b];
        case Op::multiply: return r[e.a] * r[e.b];
        case Op::minimum: return std::isnan(r[e.b]) ? r[e.b] : std::min(r[e.a], r[e.b]);
        case Op::maximum: return std::isnan(r[e.b]) ? r[e.b] : std::max(r[e.a], r[e.b]);
        case Op::abs: return std::abs(r[e.a]);
        case Op::square: return r[e.a] * r[e.a];
        case Op::cube: return r[e.a] * r[e.a] * r[e.a];
        case Op::half: return r[e.a] < 0. ? r[e.a] * .5 : r[e.a];
        case Op::quarter: return r[e.a] < 0. ? r[e.a] * .25 : r[e.a];
        case Op::squeeze: {
            const auto x = std::clamp(r[e.a], -1., 1.);
            return .5 * x - x * x * x / 24.;
        }
        }
        throw std::logic_error("unknown density operation");
    }

    template<int stride, int margin = 0>
    std::vector<double> evaluate(contracts::ChunkPos pos) const {
        constexpr auto limit = contracts::world_border / 16;
        if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
            throw std::out_of_range("density column outside world bounds");
        const auto origin = contracts::chunk_origin(pos, shape.min_y);
        // Interpolation corners must remain on the original global grid.
        // Round the window out to whole noise cells before sampling.
        const int pad = margin ? width : 0;
        const int extent = 16 + 2 * pad;
        IslandDensity::Window window;
        std::vector<Grid> samples;
        std::vector<double> registers(steps.size());
        // A flat cache samples the argument at the lower X and Z edge
        // of every global 4x4 tile at Y=0. Keep this pass independent of
        // the interpolation grid, whose cell width can exceed four.
        const int across = extent / 4 + 1;
        std::vector<double> sheet;
        if (!tiles.empty()) {
            sheet.reserve(across * across * tiles.size());
            for (int z = 0; z <= extent; z += 4) for (int x = 0; x <= extent; x += 4) {
                const Position at{origin.x + x - pad, 0, origin.z + z - pad};
                for (int i : plane) registers[i] = value(steps[i], at, registers, &window);
                for (int i : tiles) sheet.push_back(registers[i]);
            }
        }
        const auto load_tiles = [&](int x, int z) {
            auto offset = ((z / 4) * across + x / 4) * tiles.size();
            for (int i : tiles) registers[i] = sheet[offset++];
        };
        if (!grids.empty()) {
            for (std::size_t i = 0; i < grids.size(); ++i) samples.emplace_back(width, height, shape.height, extent);
            for (int z = 0; z <= extent; z += width) for (int x = 0; x <= extent; x += width) {
                load_tiles(x, z);
                for (int y = 0; y <= shape.height; y += height) {
                    const Position at{origin.x + x - pad, origin.y + y, origin.z + z - pad};
                    for (int i : corners) {
                        if (y && steps[i].constant_y) continue;
                        registers[i] = value(steps[i], at, registers, &window);
                    }
                    for (int i : grids) {
                        auto& grid = samples[steps[i].resource];
                        grid.points[grid.index(x / width, y / height, z / width)] = registers[i];
                    }
                }
            }
        }
        constexpr int side = (16 + 2 * margin) / stride;
        std::vector<double> out(side * side * (shape.height / stride));
        for (int z = 0; z < side * stride; z += stride) for (int x = 0; x < side * stride; x += stride) {
            load_tiles(x + pad - margin, z + pad - margin);
            for (int y = 0; y < shape.height; y += stride) {
                const Position at{origin.x + x - margin, origin.y + y, origin.z + z - margin};
                for (int i : blocks) {
                    const auto& step = steps[i];
                    if (y && step.constant_y) continue;
                    registers[i] = step.op == Op::grid
                        ? samples[step.resource].at(x + pad - margin, y, z + pad - margin)
                        : value(step, at, registers, &window);
                }
                out[(y / stride * side + z / stride) * side + x / stride] = resolved(registers[root]);
            }
        }
        return out;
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
        for (int index : {step.a, step.b, step.c})
            if (step.op != Op::flat && index >= 0 && !plan.steps[index].constant_y) step.constant_y = false;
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
            return emit({.op = Op::islands, .bound = .84375});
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

bool SpatialDensity::direct_quart() const noexcept { return plan_->grids.empty(); }

bool SpatialDensity::constant_y() const noexcept { return plan_->steps[plan_->root].constant_y; }

bool SpatialDensity::uses_noise() const noexcept {
    return plan_->terrain || plan_->islands || !plan_->noises.empty();
}

double SpatialDensity::point(int x, int y, int z, std::vector<double>& work) const {
    // External samplers query the function directly, outside a noise
    // interpolation cell. A flat cache still belongs to its 4x4 tile.
    const auto& plan = *plan_;
    work.resize(plan.steps.size());
    if (!plan.tiles.empty()) {
        const Position corner{x & ~3, 0, z & ~3};
        for (int i : plan.plane) work[i] = plan.value(plan.steps[i], corner, work);
    }
    for (int i = 0; i <= plan.root; ++i) {
        const auto& step = plan.steps[i];
        if (step.op != Op::flat) work[i] = plan.value(step, {x, y, z}, work);
    }
    const auto result = plan.resolved(work[plan.root]);
    if (!std::isfinite(result)) throw std::invalid_argument("non-finite point density");
    return result;
}

std::optional<int> SpatialDensity::preliminary_height(int x, int z, std::vector<double>& work) const {
    const int bottom = plan_->shape.min_y;
    for (int y = bottom + plan_->shape.height; y >= bottom; y -= plan_->height)
        if (point(x & ~3, y, z & ~3, work) > 25. / 64.) return y;
    return {};
}
PreliminarySurface SpatialDensity::preliminary_surface(contracts::ChunkPos pos) const {
    constexpr auto limit = contracts::world_border / 16;
    if (pos.x < -limit || pos.x >= limit || pos.z < -limit || pos.z >= limit)
        throw std::out_of_range("preliminary column outside world bounds");
    const auto origin = contracts::chunk_origin(pos, plan_->shape.min_y);
    PreliminarySurface levels{};
    std::vector<double> values(plan_->steps.size());
    for (int corner = 0; corner < 4; ++corner) {
        const int x = origin.x + (corner % 2) * 16;
        const int z = origin.z + (corner / 2) * 16;
        // Each corner is shared with three other chunks. Interpolation
        // is the identity here. Flat caches take their value at Y=0.
        for (int i = 0; i <= plan_->root; ++i)
            values[i] = plan_->value(plan_->steps[i], {x, 0, z}, values);
        for (int y = origin.y + plan_->shape.height; y >= origin.y; y -= plan_->height) {
            for (int i = 0; i <= plan_->root; ++i) {
                const auto& step = plan_->steps[i];
                if (!step.constant_y) values[i] = plan_->value(step, {x, y, z}, values);
            }
            if (values[plan_->root] > 25. / 64.) {
                levels[corner] = y;
                break;
            }
        }
    }
    return levels;
}

std::vector<double> SpatialDensity::column(contracts::ChunkPos pos) const {
    return plan_->evaluate<1>(pos);
}

std::vector<double> SpatialDensity::quart_column(contracts::ChunkPos pos) const {
    return plan_->evaluate<4>(pos);
}

std::vector<double> SpatialDensity::quart_window(contracts::ChunkPos pos) const {
    return plan_->evaluate<4, 4>(pos);
}

} // namespace circuit::server
