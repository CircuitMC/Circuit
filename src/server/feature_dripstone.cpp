// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_trees.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <cmath>
#include <numbers>

namespace circuit::server::features {
namespace {
using namespace trees;

using FloatDraw = std::function<float(Stream&)>;
FloatDraw real(const Json& data, std::string_view key, float lower, float upper) {
    const auto& value = field(data, key);
    if (value.kind() == Kind::number) {
        auto v = static_cast<float>(number(data, key, lower, upper));
        return [v](Stream&) { return v; };
    }
    const auto& type = text(value, "type");
    if (type == "minecraft:uniform") {
        fields(value, 3);
        const auto lo = static_cast<float>(number(value, "min_inclusive", lower, upper));
        const auto hi = static_cast<float>(number(value, "max_exclusive", lo, upper));
        if (hi <= lo) unsupported("empty real distribution");
        return [lo, hi](Stream& r) { return lo + (hi - lo) * r.unit(); };
    }
    if (type == "minecraft:clamped_normal") {
        fields(value, 5);
        const auto mean = static_cast<float>(number(value, "mean", -1024., 1024.));
        const auto scale = static_cast<float>(number(value, "deviation", 0, 1024.));
        const auto lo = static_cast<float>(number(value, "min", lower, upper));
        const auto hi = static_cast<float>(number(value, "max", lo, upper));
        return [mean, scale, lo, hi](Stream& r) { return std::clamp(mean + scale * float(r.normal()), lo, hi); };
    }
    unsupported("dripstone real provider");
}

bool void_or_water(Window& v, Site p) {
    const auto& here = v.at(p);
    return v.inside(p) && (here.air || here.name == "water");
}
std::optional<Site> boundary(Window& v, Site q, int dir, int range) {
    for (int i = 0; i < range; ++i) {
        v.consume();
        q = up(q, dir);
        if (!v.inside(q)) break;
        if (!void_or_water(v, q)) return q;
    }
    return {};
}

struct Rock {
    Slot block;
    Names allowed;
    explicit Rock(const Compiler& c) : block(c.block("minecraft:dripstone_block")) {
        if (auto tag = c.packs.tag("block", "minecraft:dripstone_replaceable_blocks")) {
            for (const auto& name : *tag) {
                auto key = gameplay::registry::find_block(c.plan.release, name);
                if (!key) unsupported("dripstone block tag");
                allowed.insert(gameplay::registry::game_name(*key));
            }
        } else allowed = {"stone", "granite", "diorite", "andesite", "tuff", "deepslate"};
    }
    bool suitable(Window& v, Site p) const { return v.get(p) == block || allowed.contains(v.at(p).name); }
    bool replace(Window& v, Site p) const {
        if (v.get(p) == block) return true;
        return allowed.contains(v.at(p).name) && v.put(p, block);
    }
};

struct Tips : Rock {
    std::array<std::array<std::array<Slot, 2>, 5>, 2> shapes{};
    explicit Tips(const Compiler& c) : Rock(c) {
        auto& table = c.plan.materials;
        const auto base = c.block("minecraft:pointed_dripstone");
        constexpr std::array keys{"tip", "tip_merge", "frustum", "middle", "base"};
        for (int side = 0; side < 2; ++side) {
            auto facing = table.alter(base, "vertical_direction", side ? "up" : "down");
            for (int i = 0; i < 5; ++i) {
                auto shape = table.alter(facing, "thickness", keys[i]);
                shapes[side][i][0] = table.alter(shape, "waterlogged", "false");
                shapes[side][i][1] = table.alter(shape, "waterlogged", "true");
            }
        }
    }
    void column(Window& v, Site p, int dir, int height, bool joined) const {
        for (int i = 0; i < height; ++i) {
            const auto here = up(p, i * dir);
            const int part = i == height - 1 ? int(joined) : i == height - 2 ? 2 : i == 0 ? 4 : 3;
            v.put(here, shapes[dir > 0][part][v.at(here).water]);
        }
    }
};

Action pointed(const Compiler& c, const Json& data) {
    fields(data, 4);
    auto tall = chance(data, "chance_of_taller_dripstone");
    auto direct = chance(data, "chance_of_directional_spread");
    auto more = chance(data, "chance_of_spread_radius2");
    auto outer = chance(data, "chance_of_spread_radius3");
    return [tips = Tips(c), tall, direct, more, outer](Window& v, Site p, Stream& r) {
        if (!void_or_water(v, p)) return false;
        const bool above = tips.suitable(v, up(p)), below = tips.suitable(v, up(p, -1));
        if (!above && !below) return false;
        const int dir = above && (!below || r.below(2)) ? -1 : 1;
        auto root = up(p, -dir);
        tips.replace(v, root);
        for (auto d : sides) {
            if (r.unit() >= direct) continue;
            auto q = root.relative(d);
            tips.replace(v, q);
            if (r.unit() >= more) continue;
            q = q.relative(contracts::all_directions[r.below(6)]);
            tips.replace(v, q);
            if (r.unit() < outer) tips.replace(v, q.relative(contracts::all_directions[r.below(6)]));
        }
        const int n = r.unit() < tall && void_or_water(v, up(p, dir)) ? 2 : 1;
        tips.column(v, p, dir, n, false);
        return true;
    };
}

struct Cluster {
    Tips rock;
    Slot water;
    Draw height, radius, layer;
    FloatDraw wetness, density;
    int range, bias, edge, delta, deviation;
    float chance_at_edge;
    explicit Cluster(const Compiler& c, const Json& d)
        : rock(c), water(c.block("minecraft:water")), height(provider(field(d, "height"), 1, 128)),
          radius(provider(field(d, "radius"), 1, 64)), layer(provider(field(d, "dripstone_block_layer_thickness"), 0, 128)),
          wetness(real(d, "wetness", 0, 1)), density(real(d, "density", 0, 1)),
          range(integer(d, "floor_to_ceiling_search_range", 1, 512)),
          bias(integer(d, "max_distance_from_center_affecting_height_bias", 1, 128)),
          edge(integer(d, "max_distance_from_edge_affecting_chance_of_dripstone_column", 1, 128)),
          delta(integer(d, "max_stalagmite_stalactite_height_diff", 0, 128)),
          deviation(integer(d, "height_deviation", 0, 128)),
          chance_at_edge(chance(d, "chance_of_dripstone_column_at_max_distance_from_center")) {
        fields(d, 11);
    }

    bool pool(Window& v, Site p) const {
        if (!rock.suitable(v, p) || !v.at(up(p, -1)).solid) return false;
        for (auto d : sides) {
            const auto& m = v.at(p.relative(d));
            if (!m.water && !m.solid) return false;
        }
        return true;
    }

    bool draw(Window& v, Site p, Stream& r) const {
        if (!void_or_water(v, p)) return false;
        const int h = height(r);
        const auto wet = wetness(r), fill = density(r);
        const int rx = radius(r), rz = radius(r);
        bool changed{};
        for (int x = -rx; x <= rx; ++x)
            for (int z = -rz; z <= rz; ++z) {
                Site q = shift(p, x, 0, z);
                if (!void_or_water(v, q)) continue;
                const auto ceiling = boundary(v, q, 1, range);
                auto floor = boundary(v, q, -1, range);
                if (!ceiling && !floor) continue;
                if (floor && r.unit() < wet && pool(v, *floor)) {
                    changed |= v.put(*floor, water);
                    floor = up(*floor, -1);
                }
                const int space = (ceiling ? ceiling->y : q.y + range) - (floor ? floor->y : q.y - range) - 1;
                if (space <= 0) continue;
                const int distance = std::min(rx - std::abs(x), rz - std::abs(z));
                const auto probability = std::lerp(chance_at_edge, 1.f, std::min(1.f, float(distance) / edge));
                auto length = [&] {
                    if (r.unit() >= fill) return 0;
                    const int cap = std::min(h, space);
                    const float mean = cap * .5f * std::max(0.f, 1.f - float(std::abs(x) + std::abs(z)) / bias);
                    return static_cast<int>(std::clamp(mean + deviation * r.normal(), 0., double(cap)));
                };
                auto attach = [&](std::optional<Site> base, int step) {
                    if (r.unit() >= probability || !base || !rock.suitable(v, *base)) return false;
                    int n = layer(r);
                    for (int i = 0; i < n; ++i) {
                        if (!rock.replace(v, up(*base, i * step))) break;
                        changed = true;
                    }
                    return rock.suitable(v, *base);
                };
                int down = attach(ceiling, 1) ? length() : 0;
                int rise = 0;
                if (attach(floor, -1)) rise = down ? std::clamp(down + r.below(2 * delta + 1) - delta, 0, h) : length();
                if (rise + down > space) {
                    const int low = std::max(0, space - rise);
                    down = low + r.below(std::min(space, down) - low + 1);
                    rise = space - down;
                }
                const bool joined = down > 0 && rise > 0 && down + rise == space && r.below(2);
                if (ceiling && down) rock.column(v, up(*ceiling, -1), -1, down, joined);
                if (floor && rise) rock.column(v, up(*floor), 1, rise, joined);
                changed |= rise > 0 || down > 0;
            }
        return changed;
    }
};

struct Large {
    Rock rock;
    Draw radius;
    FloatDraw height, tip, foot, wind;
    int range, threshold;
    float ratio, min_blunt;
    explicit Large(const Compiler& c, const Json& d)
        : rock(c), radius(provider(field(d, "column_radius"), 1, 64)),
          height(real(d, "height_scale", .01f, 20)), tip(real(d, "stalactite_bluntness", .01f, 10)),
          foot(real(d, "stalagmite_bluntness", .01f, 10)), wind(real(d, "wind_speed", 0, 2)),
          range(integer(d, "floor_to_ceiling_search_range", 1, 512)),
          threshold(integer(d, "min_radius_for_wind", 0, 128)),
          ratio(chance(d, "max_column_radius_to_cave_height_ratio")),
          min_blunt(static_cast<float>(number(d, "min_bluntness_for_wind", 0., 10.))) {
        fields(d, 9);
    }
    bool draw(Window& v, Site p, Stream& rng) const {
        if (!void_or_water(v, p)) return false;
        auto base = boundary(v, p, -1, range), roof = boundary(v, p, 1, range);
        if (!base || !roof || roof->y - base->y < 5) return false;
        const int gap = roof->y - base->y - 1;
        const int r = std::min(radius(rng), std::max(1, int(gap * ratio)));
        const auto upper = height(rng), a = tip(rng), lower = height(rng), b = foot(rng);
        const bool slant = r >= threshold && a >= min_blunt && b >= min_blunt;
        const float speed = slant ? wind(rng) : 0;
        const float angle = slant ? rng.unit() * 2 * std::numbers::pi_v<float> : 0;
        bool changed{};
        const auto cone = [&](Site anchor, int step, float scale, float blunt) {
            if (!rock.suitable(v, anchor)) return;
            int reach = r;
            // A narrow base is preferable to a detached cone over a ledge.
            while (reach > 1 && std::ranges::any_of(sides, [&](Direction d) {
                return !rock.suitable(v, anchor.relative(d, reach));
            })) reach /= 2;
            for (int x = -reach; x <= reach; ++x)
                for (int z = -reach; z <= reach; ++z) {
                    const auto distance = std::hypot(x, z);
                    if (distance > reach) continue;
                    const double f = std::max<double>(blunt, distance) / reach;
                    const double shape = .75 * std::pow(f, 4. / 3.) - std::pow(f, 2. / 3.) - std::log(f) / 3. + .25;
                    const int n = std::clamp(static_cast<int>(shape * reach * scale * (.8 + .2 * rng.unit())), 0, gap);
                    for (int i = 1; i <= n; ++i) {
                        v.consume();
                        const auto y = anchor.y + step * i;
                        const auto bend = speed * (p.y - y);
                        Site q{p.x + x + int(std::floor(std::cos(angle) * bend)), y,
                               p.z + z + int(std::floor(std::sin(angle) * bend))};
                        if (void_or_water(v, q)) changed |= v.put(q, rock.block);
                        else if (v.at(q).solid) break;
                    }
                }
        };
        cone(*roof, -1, upper, a);
        cone(*base, 1, lower, b);
        return changed;
    }
};
} // namespace

Action Compiler::dripstone(std::string_view id, const Json& data) const {
    if (id == "minecraft:pointed_dripstone") return pointed(*this, data);
    if (id == "minecraft:dripstone_cluster")
        return [s = Cluster(*this, data)](Window& v, Site p, Stream& r) { return s.draw(v, p, r); };
    if (id == "minecraft:large_dripstone")
        return [s = Large(*this, data)](Window& v, Site p, Stream& r) { return s.draw(v, p, r); };
    return {};
}
} // namespace circuit::server::features
