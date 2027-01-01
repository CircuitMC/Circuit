// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_program.hpp"
#include "density_json.hpp"
#include <circuit/gameplay/simplex.hpp>
#include <cmath>
#include <limits>

namespace circuit::server::features {
namespace {
using namespace density_json;
using contracts::Direction;

Surface heightmap(const Json& data) {
    const auto& name = text(data, "heightmap");
    if (name == "MOTION_BLOCKING") return Surface::motion;
    if (name == "MOTION_BLOCKING_NO_LEAVES") return Surface::no_leaves;
    if (name == "OCEAN_FLOOR") return Surface::ocean;
    if (name == "WORLD_SURFACE") return Surface::world;
    if (name == "OCEAN_FLOOR_WG") return Surface::initial_ocean;
    if (name == "WORLD_SURFACE_WG") return Surface::initial_world;
    unsupported("feature height map");
}

double noise(Site p, double divisor) {
    static constexpr gameplay::Simplex2D field{gameplay::LevelRandom(2345)};
    return field.sample(p.x / divisor, p.z / divisor);
}

Action repeated(std::function<int(Site, Stream&)> count, Action next) {
    return [count = std::move(count), next = std::move(next)](Window& view, Site p, Stream& random) {
        const int n = count(p, random);
        bool done = false;
        for (int i = 0; i < n; ++i) {
            view.consume();
            done |= next(view, p, random);
        }
        return done;
    };
}

Site spread(Site p, Stream& random) {
    p.x += random.below(16);
    p.z += random.below(16);
    return p;
}

bool open(const Material& m) { return m.air || m.name == "water" || m.name == "lava"; }

std::optional<Site> floor(Window& view, Site p, int layer) {
    p.y = view.top(p, Surface::motion);
    bool gap = open(view.at(p));
    for (; p.y > view.plan.shape.min_y; --p.y) {
        const auto& base = view.at(p.relative(Direction::down));
        if (gap && !open(base) && base.name != "bedrock" && layer-- == 0) return p;
        gap = open(base);
    }
    return {};
}

// Generator revision `placement` draws the sites of every layer before the
// first feature grows, as recorded worlds with a single such feature show:
// before it, only the first site of a column agreed.
Action layers(Draw count, Action next) {
    return [count = std::move(count), next = std::move(next)](Window& view, Site p, Stream& random) {
        bool done = false;
        const bool settle = view.plan.biomes.placement;
        std::vector<Site> sites;
        for (int layer = 0; layer < view.plan.shape.height; ++layer) {
            const int tries = count(random);
            bool found = false;
            for (int i = 0; i < tries; ++i) {
                view.consume();
                if (const auto site = floor(view, spread(p, random), layer)) {
                    found = true;
                    if (settle) sites.push_back(*site);
                    else done |= next(view, *site, random);
                }
            }
            if (!found) break;
        }
        for (const auto site : sites) done |= next(view, site, random);
        return done;
    };
}

Action filter(Predicate predicate, Action next) {
    return [predicate = std::move(predicate), next = std::move(next)](Window& view, Site p, Stream& random) {
        return predicate(view, p) && next(view, p, random);
    };
}

Action stage(const Compiler& compiler, const Json& modifier, const Mask& eligible, Action next) {
    const auto& type = text(modifier, "type");
    const auto size = modifier.members().size();
    if (type == "minecraft:in_square" && size == 1) {
        return [next = std::move(next)](Window& view, Site p, Stream& random) {
            return next(view, spread(p, random), random);
        };
    }
    if (type == "minecraft:biome" && size == 1)
        return filter([eligible](Window& view, Site p) { return eligible.test(view.biome(p)); }, std::move(next));
    if (type == "minecraft:rarity_filter" && size == 2) {
        const float chance = 1.f / integer(modifier, "chance", 1, std::numeric_limits<int>::max());
        return [chance, next = std::move(next)](Window& view, Site p, Stream& random) {
            return random.unit() < chance && next(view, p, random);
        };
    }
    if (type == "minecraft:count" && size == 2) {
        auto count = provider(field(modifier, "count"), 0, 256);
        return repeated([count = std::move(count)](Site, Stream& random) { return count(random); }, std::move(next));
    }
    if (type == "minecraft:count_on_every_layer" && size == 2)
        return layers(provider(field(modifier, "count"), 0, 256), std::move(next));
    if (type == "minecraft:height_range" && size == 2) {
        auto y = altitude(field(modifier, "height"), compiler.plan.generated, compiler.plan.biomes.placement);
        return [y = std::move(y), next = std::move(next)](Window& view, Site p, Stream& random) {
            p.y = y(random);
            return next(view, p, random);
        };
    }
    if (type == "minecraft:heightmap" && size == 2) {
        return [map = heightmap(modifier), next = std::move(next)](Window& view, Site p, Stream& random) {
            p.y = view.top(p, map);
            return p.y > view.plan.shape.min_y && next(view, p, random);
        };
    }
    if (type == "minecraft:surface_relative_threshold_filter") {
        constexpr int min = std::numeric_limits<int>::min(), max = std::numeric_limits<int>::max();
        const bool low = modifier.find("min_inclusive"), high = modifier.find("max_inclusive");
        const int a = low ? integer(modifier, "min_inclusive", min, max) : min;
        const int b = high ? integer(modifier, "max_inclusive", a, max) : max;
        if (size != 2u + low + high) unsupported("relative threshold range");
        return filter([a, b, map = heightmap(modifier)](Window& view, Site p) {
            const int delta = p.y - view.top(p, map);
            return a <= delta && delta <= b;
        }, std::move(next));
    }
    if (type == "minecraft:surface_water_depth_filter" && size == 2) {
        const int depth = integer(modifier, "max_water_depth", 0, std::numeric_limits<int>::max());
        return filter([depth](Window& view, Site p) {
            return view.top(p, Surface::world) - view.top(p, Surface::ocean) <= depth;
        }, std::move(next));
    }
    if (type == "minecraft:block_predicate_filter" && size == 2)
        return filter(compiler.predicate(field(modifier, "predicate")), std::move(next));
    if (type == "minecraft:random_offset" && size == 3) {
        auto xz = provider(field(modifier, "xz_spread"), -16, 16);
        auto y = provider(field(modifier, "y_spread"), -16, 16);
        return [xz = std::move(xz), y = std::move(y), next = std::move(next)](Window& view, Site p, Stream& random) {
            p.x += xz(random);
            p.y += y(random);
            p.z += xz(random);
            return next(view, p, random);
        };
    }
    if (type == "minecraft:environment_scan") {
        const auto dir = direction(text(modifier, "direction_of_search"));
        const int steps = integer(modifier, "max_steps", 1, 32);
        const bool limited = modifier.find("allowed_search_condition");
        if ((dir != Direction::up && dir != Direction::down) || size != 4u + limited)
            unsupported("vertical search");
        auto target = compiler.predicate(field(modifier, "target_condition"));
        Predicate allowed;
        if (limited) allowed = compiler.predicate(field(modifier, "allowed_search_condition"));
        return [dir, steps, target = std::move(target), allowed = std::move(allowed),
                next = std::move(next)](Window& view, Site p, Stream& random) {
            if (allowed && !allowed(view, p)) return false;
            for (int i = 0; i < steps; ++i) {
                if (target(view, p)) return next(view, p, random);
                p = p.relative(dir);
                if (!view.inside(p)) return false;
                if (allowed && !allowed(view, p)) break;
            }
            return target(view, p) && next(view, p, random);
        };
    }
    if (type == "minecraft:fixed_placement" && size == 2) {
        const auto& list = field(modifier, "positions");
        if (list.kind() != Kind::array || list.items().size() > 4096) unsupported("fixed positions");
        std::vector<Site> sites;
        for (const auto& item : list.items()) {
            auto site = position(item, 30000000);
            if (site.y < -4064 || site.y > 4062) unsupported("fixed position height");
            sites.push_back(site);
        }
        return [sites = std::move(sites), next = std::move(next)](Window& view, Site p, Stream& random) {
            bool done = false;
            const auto chunk = contracts::chunk_of(p);
            for (const auto& pos : sites) {
                view.consume();
                if (contracts::chunk_of(pos) == chunk) done |= next(view, pos, random);
            }
            return done;
        };
    }
    if (type == "minecraft:noise_threshold_count" && size == 4) {
        const auto level = number(modifier, "noise_level", -1e8, 1e8);
        const auto below = integer(modifier, "below_noise", 0, 4096);
        const auto above = integer(modifier, "above_noise", 0, 4096);
        return repeated([level, below, above](Site p, Stream&) { return noise(p, 200.) < level ? below : above; },
                        std::move(next));
    }
    if (type == "minecraft:noise_based_count") {
        const bool offset = modifier.find("noise_offset");
        if (size != 3u + offset) unsupported("noise offset");
        const double bias = offset ? number(modifier, "noise_offset", -64., 64.) : 0.;
        const double scale = number(modifier, "noise_factor", 1., 1e9);
        const auto ratio = integer(modifier, "noise_to_count_ratio", 0, 4096);
        return repeated([scale, bias, ratio](Site p, Stream&) {
            return static_cast<int>(std::ceil((noise(p, scale) + bias) * ratio));
        }, std::move(next));
    }
    unsupported(type);
}
} // namespace

Action Compiler::modifiers(const Json& list, const Mask& eligible, Action next) const {
    if (list.kind() != Kind::array || list.items().size() > 64) unsupported("placement list");
    const auto& entries = list.items();
    for (auto i = entries.rbegin(); i != entries.rend(); ++i)
        next = stage(*this, *i, eligible, std::move(next));
    return next;
}

} // namespace circuit::server::features
