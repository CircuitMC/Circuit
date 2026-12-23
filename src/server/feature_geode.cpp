// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_caves.hpp"
#include "terrain_noise.hpp"
#include <bit>
#include <cmath>
#include <limits>

namespace circuit::server::features {
namespace {
using namespace caves;

struct Range {
    Draw pick;
    int maximum{};
};

Range distribution(const Json& data, std::string_view key, int lo, int hi, int limit = 20) {
    if (!data.find(key)) return {[lo, hi](Stream& rng) { return lo + rng.below(1 + hi - lo); }, hi};
    const auto& node = field(data, key);
    auto pick = provider(node, 1, limit);
    if (node.kind() == Kind::number) hi = static_cast<int>(node.as_number());
    else if (node.find("max_inclusive")) hi = integer(node, "max_inclusive", 1, limit);
    else if (node.find("value")) hi = integer(node, "value", 1, limit);
    else if (key == "outer_wall_distance") unsupported("geode distribution without an upper bound");
    return {std::move(pick), hi};
}

double decimal(const Json& o, std::string_view key, double initial, double lo = 0., double hi = 1.) {
    return o.find(key) ? number(o, key, lo, hi) : initial;
}

template<std::size_t N>
void schema(const Json& node, const std::array<const char*, N>& names) {
    if (node.kind() != Kind::object) unsupported("geode object");
    for (const auto& [key, entry] : node.members()) {
        if (std::ranges::find(names, key) == names.end()) unsupported(key);
        (void)field(node, key);
    }
}

struct Cluster {
    std::array<std::array<Slot, 2>, 6> poses;
    Cluster(const Compiler& c, const Json& data) {
        constexpr std::array facing{"down", "up", "north", "south", "west", "east"};
        auto& table = c.plan.materials;
        const auto base = c.state(data);
        const auto props = gameplay::registry::properties(table[base].raw);
        const bool oriented = std::ranges::any_of(props, [](const auto& x) { return x.first == "facing"; });
        const bool wet = std::ranges::any_of(props, [](const auto& x) { return x.first == "waterlogged"; });
        for (unsigned i = 0; i < facing.size(); ++i) {
            auto v = oriented ? table.alter(base, "facing", facing[i]) : base;
            poses[i][0] = wet ? table.alter(v, "waterlogged", "false") : v;
            poses[i][1] = wet ? table.alter(v, "waterlogged", "true") : v;
        }
    }
    void place(Window& view, Site p) const {
        for (auto d : contracts::all_directions) {
            const auto q = p.relative(d);
            const auto& cell = view.at(q);
            const bool flooded = cell.block == gameplay::blocks::water_source();
            if (!cell.air && !flooded) continue;
            if (view.put(q, poses[std::to_underlying(d)][flooded])) break;
        }
    }
};

struct Focus {
    Site center{};
    int bias{};
    double weight(Site p) const {
        const int x = center.x - p.x, y = center.y - p.y, z = center.z - p.z;
        const auto value = x * x + y * y + z * z + bias;
        return value ? 1. / std::sqrt(value) : std::numeric_limits<double>::infinity();
    }
};

struct Geode {
    State center, inner, alternate, middle, outer;
    std::vector<Cluster> buds;
    std::optional<TerrainNoise> noise;
    Range distance, points, offset;
    Names forbidden, invalid;
    Slot air;
    double crack_chance, crack_size, irregularity, alternate_chance, bud_chance;
    bool require_alternate;
    int crack_offset, minimum, maximum, tolerance;
    std::array<double, 4> sizes;

    Geode(const Compiler& c, const Json& o)
        : distance(distribution(o, "outer_wall_distance", 4, 5)),
          points(distribution(o, "distribution_points", 3, 4)), offset(distribution(o, "point_offset", 1, 2, 10)),
          invalid(targets(c, "minecraft:geode_invalid_blocks", {"bedrock","water","lava","ice","packed_ice","blue_ice"})),
          air(c.block("minecraft:air")), irregularity(decimal(o, "noise_multiplier", .05)),
          alternate_chance(decimal(o, "use_alternate_layer0_chance", 0.)),
          bud_chance(decimal(o, "use_potential_placements_chance", .35)),
          require_alternate(option(o, "placements_require_layer0_alternate", true)),
          minimum(o.find("min_gen_offset") ? integer(o, "min_gen_offset", -16, 16) : -16),
          maximum(o.find("max_gen_offset") ? integer(o, "max_gen_offset", minimum, 16) : 16),
          tolerance(integer(o, "invalid_blocks_threshold", 0, 64)) {
        schema(o, std::array{"blocks", "layers", "crack", "outer_wall_distance", "distribution_points", "point_offset",
            "invalid_blocks_threshold", "noise_multiplier", "use_alternate_layer0_chance", "use_potential_placements_chance",
            "placements_require_layer0_alternate", "min_gen_offset", "max_gen_offset"});
        const auto& b = object(o, "blocks", 8);
        const auto& l = field(o, "layers");
        const auto& fissure = field(o, "crack");
        schema(l, std::array{"filling", "inner_layer", "middle_layer", "outer_layer"});
        schema(fissure, std::array{"generate_crack_chance", "base_crack_size", "crack_point_offset"});
        sizes = {decimal(l, "filling", 1.7, .01, 50), decimal(l, "inner_layer", 2.2, .01, 50),
                 decimal(l, "middle_layer", 3.2, .01, 50), decimal(l, "outer_layer", 4.2, .01, 50)};
        crack_chance = decimal(fissure, "generate_crack_chance", 1.);
        crack_size = decimal(fissure, "base_crack_size", 2., 0., 5.);
        crack_offset = param(fissure, "crack_point_offset", 2, 10);
        center = c.palette(field(b, "filling_provider"));
        inner = c.palette(field(b, "inner_layer_provider"));
        alternate = c.palette(field(b, "alternate_inner_layer_provider"));
        middle = c.palette(field(b, "middle_layer_provider"));
        outer = c.palette(field(b, "outer_layer_provider"));
        const auto& protected_tag = text(b, "cannot_replace");
        const auto& invalid_tag = text(b, "invalid_blocks");
        if (!protected_tag.starts_with('#') || !invalid_tag.starts_with('#')) unsupported("geode exclusions");
        forbidden = protected_tag == "#minecraft:features_cannot_replace" ? protected_cells(c) :
            c.names(field(b, "cannot_replace"));
        const auto& placements = field(b, "inner_placements");
        if (placements.kind() != Kind::array || placements.items().empty() || placements.items().size() > 64)
            unsupported("geode inner placements");
        for (const auto& entry : placements.items()) buds.emplace_back(c, entry);
        if (irregularity) {
            const auto parameters = Json::parse(R"({"firstOctave":-4,"amplitudes":[1]})");
            auto bank = TerrainNoise::compile(std::bit_cast<std::int64_t>(c.plan.seed), "minecraft:geode",
                                              *parameters, NoiseRandom::provider);
            if (!bank) unsupported("geode noise");
            noise = std::move(*bank);
        }
    }

    bool operator()(Window& view, Site p, Stream& rng) const {
        const int count = points.pick(rng);
        const double scale = static_cast<double>(count) / distance.maximum;
        std::array<double, 4> boundary;
        for (unsigned i = 0; i < sizes.size(); ++i) boundary[i] = 1. / std::sqrt(sizes[i] + (i ? scale : 0.));
        const auto width = crack_size + rng.precise() * .5 + (count > 3 ? scale : 0.);
        const double split = width > 0 ? 1. / std::sqrt(width) : std::numeric_limits<double>::infinity();
        const bool broken = rng.unit() < crack_chance;
        std::array<Focus, 20> centers{};
        int rejected{};
        for (int i = 0; i < count; ++i) {
            const Site q{p.x + distance.pick(rng), p.y + distance.pick(rng), p.z + distance.pick(rng)};
            const auto& material = view.at(q);
            if ((material.air || invalid.contains(material.name)) && ++rejected > tolerance) return false;
            centers[i] = {q, offset.pick(rng)};
        }
        std::array<Focus, 3> seam{};
        if (broken) {
            const auto corner = rng.below(4);
            const int span = 2 * count + 1;
            const auto x = corner == 0 || corner == 2 ? span : 0;
            const auto z = corner == 1 || corner == 2 ? span : 0;
            constexpr std::array heights{1, 5, 7};
            for (unsigned i = 0; i < seam.size(); ++i)
                seam[i] = {shift(p, x, heights[i], z), crack_offset};
        }
        // The three thresholds outside the cavity depend on the maximum
        // wall distance. The filling and the crack are independent fields.
        std::vector<Site> supports;
        for (int z = minimum; z <= maximum; ++z) for (int y = minimum; y <= maximum; ++y)
            for (int x = minimum; x <= maximum; ++x) {
                view.consume();
                const auto q = shift(p, x, y, z);
                const double ripple = noise ? noise->sample(q.x, q.y, q.z) * irregularity : 0.;
                double body = 0.;
                for (int i = 0; i < count; ++i) body += centers[i].weight(q) + ripple;
                if (body < boundary[3]) continue;
                double fracture = 0.;
                if (broken) for (const auto& point : seam) fracture += point.weight(q) + ripple;
                Slot value;
                if (broken && fracture >= split && body < boundary[0]) value = air;
                else if (body >= boundary[0]) value = center(rng, q);
                else if (body >= boundary[1]) {
                    const bool second = rng.unit() < alternate_chance;
                    value = (second ? alternate : inner)(rng, q);
                    if ((!require_alternate || second) && rng.unit() < bud_chance) supports.push_back(q);
                } else value = (body >= boundary[2] ? middle : outer)(rng, q);
                if (!forbidden.contains(view.at(q).name)) view.put(q, value);
            }
        for (const auto q : supports) buds[rng.below(static_cast<int>(buds.size()))].place(view, q);
        return true;
    }
};
} // namespace

Action Compiler::geode(std::string_view id, const Json& data) const {
    if (id != "minecraft:geode") return {};
    return Geode(*this, data);
}
} // namespace circuit::server::features
