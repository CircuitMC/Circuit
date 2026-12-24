// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_trees.hpp"
#include <circuit/gameplay/block_registry.hpp>

namespace circuit::server::features {
namespace {
using namespace trees;
struct Patch {
    int dy{}, range{};
    Draw radius, depth;
    State ground;
    Names allowed;
    Action plant;
    float edge{}, bottom{}, vegetation{};
    std::optional<Slot> pool;
    std::map<Slot, Slot> submerged;

    std::optional<Site> surface(Window& view, Site p) const {
        for (int i = 0; i < range && view.inside(p) && view.at(p).air; ++i) p = up(p, dy);
        for (int i = 0; i < range && view.inside(p) && !view.at(p).air; ++i) p = up(p, -dy);
        const auto rock = up(p, dy);
        if (!view.inside(p) || !view.inside(rock) || !view.at(p).air || !view.at(rock).solid) return {};
        return rock;
    }

    bool paint(Window& view, Site p, Stream& rng) const {
        int n = depth(rng);
        if (bottom > 0 && rng.unit() < bottom) ++n;
        bool painted{};
        for (int j = 0; j < n && view.inside(p); ++j, p = up(p, dy)) {
            view.consume();
            auto slot = ground(rng, p);
            const auto& prior = view.at(p);
            if (view.plan.materials[slot].name != prior.name) {
                if (!allowed.contains(prior.name)) break;
                view.put(p, slot);
            }
            painted = true;
        }
        return painted;
    }

    bool run(Window& view, Site p, Stream& rng) const {
        int xz = radius(rng) + 1, zz = radius(rng) + 1;
        std::vector<Site> targets;
        for (int x = -xz; x <= xz; ++x)
            for (int z = -zz; z <= zz; ++z) {
                view.consume();
                const auto border = int(std::abs(x) == xz) + int(std::abs(z) == zz);
                if (border == 2 || (border == 1 && (edge == 0 || rng.unit() >= edge))) continue;
                if (auto base = surface(view, shift(p, x, 0, z)); base && paint(view, *base, rng))
                    targets.push_back(*base);
            }
        if (pool) {
            // Test containment against the intact bed, before flooding any
            // of it. A missing neighbour must not depend on fill order.
            std::erase_if(targets, [&](Site q) {
                return !view.at(up(q, -1)).solid ||
                       std::ranges::any_of(sides, [&](Direction d) { return !view.at(q.relative(d)).solid; });
            });
            for (auto q : targets) view.put(q, *pool);
        }
        if (view.plan.official) trees::scatter(targets);
        for (auto q : targets) {
            if (vegetation == 0 || rng.unit() >= vegetation) continue;
            const auto at = pool ? q : up(q, -dy);
            if (plant(view, at, rng) && pool) {
                auto it = submerged.find(view.get(at));
                if (it != submerged.end()) view.put(at, it->second);
            }
        }
        return !targets.empty();
    }
};

Action vegetation(const Compiler& c, const Json& data, const Mask& mask, int depth, bool water) {
    fields(data, 10);
    auto spec = std::make_shared<Patch>();
    const auto& side = text(data, "surface");
    if (side != "floor" && side != "ceiling") unsupported("vegetation surface");
    spec->dy = side == "floor" ? -1 : 1;
    spec->range = integer(data, "vertical_range", 1, 256);
    spec->depth = provider(field(data, "depth"), 1, 128);
    spec->radius = provider(field(data, "xz_radius"), 0, 64);
    spec->edge = chance(data, "extra_edge_column_chance");
    spec->bottom = chance(data, "extra_bottom_block_chance");
    spec->vegetation = chance(data, "vegetation_chance");
    spec->ground = c.palette(field(data, "ground_state"));
    spec->allowed = c.names(field(data, "replaceable"));
    spec->plant = c.placed(field(data, "vegetation_feature"), mask, depth + 1);
    if (water) {
        spec->pool = c.block("minecraft:water");
        auto& table = c.plan.materials;
        for (Slot v = 0, n = static_cast<Slot>(table.slots.size()); v < n; ++v) {
            const auto name = table[v].name;
            if (name == "small_dripleaf" || name == "big_dripleaf_stem" || name == "big_dripleaf")
                spec->submerged[v] = table.alter(v, "waterlogged", "true");
        }
    }
    return [spec = std::move(spec)](Window& v, Site p, Stream& r) { return spec->run(v, p, r); };
}

struct RootSystem {
    Predicate allowed;
    Action tree;
    State soil, hanging;
    Names replace;
    int height{}, water{}, space{}, radius{}, tries{}, spread{}, span{}, attempts{};
    bool run(Window& view, Site p, Stream& rng) const {
        if (!view.at(p).air) return false;
        for (int h = 1; h <= height; ++h) {
            const auto spot = up(p, h);
            if (!view.inside(spot)) return false;
            view.consume();
            if (!allowed(view, spot)) continue;
            int n = 1;
            for (; n <= space; ++n) {
                const auto above = up(spot, n);
                if (!view.inside(above) || (!view.at(above).air && !(n <= water && view.at(above).water))) break;
            }
            if (n <= space) continue;
            const auto& base = view.at(up(spot, -1));
            if (base.lava || !base.solid) return false;
            if (!tree(view, spot, rng)) continue;
            for (int y = 0; y < h; ++y) {
                for (int i = 0; i < tries; ++i) {
                    view.consume();
                    Site q{p.x + rng.difference(radius - 1), p.y + y, p.z + rng.difference(radius - 1)};
                    if (replace.contains(view.at(q).name)) view.put(q, soil(rng, q));
                }
            }
            for (int i = 0; i < attempts; ++i) {
                view.consume();
                const auto q = rng.offset(p, spread - 1, std::max(0, span - 1));
                if (view.at(q).air && view.at(up(q)).solid) view.put(q, hanging(rng, q));
            }
            return true;
        }
        return false;
    }
};

Action system(const Compiler& c, const Json& data, const Mask& mask, int depth) {
    fields(data, 13);
    auto s = std::make_shared<RootSystem>();
    s->tree = c.placed(field(data, "feature"), mask, depth + 1);
    s->allowed = c.predicate(field(data, "allowed_tree_position"));
    s->soil = c.palette(field(data, "root_state_provider"));
    s->hanging = c.palette(field(data, "hanging_root_state_provider"));
    s->replace = c.names(field(data, "root_replaceable"));
    s->height = integer(data, "root_column_max_height", 1, 4096);
    s->water = integer(data, "allowed_vertical_water_for_tree", 0, 64);
    s->space = integer(data, "required_vertical_space_for_tree", 1, 128);
    s->radius = integer(data, "root_radius", 1, 64);
    s->tries = integer(data, "root_placement_attempts", 1, 1024);
    s->spread = integer(data, "hanging_root_radius", 1, 64);
    s->span = integer(data, "hanging_roots_vertical_span", 0, 64);
    s->attempts = integer(data, "hanging_root_placement_attempts", 1, 1024);
    return [s = std::move(s)](Window& v, Site p, Stream& rng) { return s->run(v, p, rng); };
}

Decorator on_logs(const Compiler& c, const Json& node) {
    fields(node, 4);
    auto material = c.palette(field(node, "block_provider"));
    std::vector<Direction> directions;
    const auto& list = field(node, "directions");
    if (list.kind() != Kind::array || list.items().empty() || list.items().size() > 6)
        unsupported("log attachment directions");
    for (const auto& dir : list.items()) {
        if (dir.kind() != Kind::string) unsupported("log attachment direction");
        directions.push_back(direction(dir.as_string()));
    }
    return [material = std::move(material), directions, probability = chance(node)](Growth& g) {
        auto logs = g.logs;
        for (int i = static_cast<int>(logs.size()); i > 1; --i) std::swap(logs[i - 1], logs[g.rng.below(i)]);
        for (const auto p : logs) {
            const auto dir = directions[g.rng.below(static_cast<int>(directions.size()))];
            auto target = p.relative(dir);
            if (g.rng.unit() < probability && g.view.at(target).air)
                g.view.put(target, material(g.rng, target));
        }
    };
}

Action fallen(const Compiler& c, const Json& data, const Mask& mask, int depth) {
    fields(data, 4);
    auto trunk = std::make_shared<Tree>();
    trunk->trunk = c.palette(field(data, "trunk_provider"));
    const auto length = provider(field(data, "log_length"), 1, 64);
    auto& table = c.plan.materials;
    for (Slot v = 0; v < trunk->trunk.values.size(); ++v) {
        if (!trunk->trunk.values[v]) continue;
        const auto x = table.alter(v, "axis", "x");
        const auto z = table.alter(v, "axis", "z");
        trunk->axes[v] = {x, z};
        table.logs.set(x).set(z).set(v);
    }
    auto extra = [&](std::string_view key) {
        const auto& list = field(data, key);
        if (list.kind() != Kind::array || list.items().size() > 64) unsupported("fallen log decorations");
        std::vector<Decorator> result;
        for (const auto& d : list.items())
            result.push_back(text(d, "type") == "minecraft:attached_to_logs" ? on_logs(c, d) : decoration(c, d, mask, depth));
        return result;
    };
    auto stump = extra("stump_decorators");
    auto log = extra("log_decorators");
    return [trunk, length, stump = std::move(stump), log = std::move(log)](Window& view, Site p, Stream& random) {
        Growth g{*trunk, view, random, p, 1, 0, 0};
        if (!g.log(p)) return false;
        for (const auto& d : stump) d(g);
        g.logs.clear();
        const auto dir = g.side();
        const int n = length(random) - 2;
        auto start = up(p.relative(dir, 2 + random.below(2)), 1);
        for (int i = 0; i < 6 && g.open(start); ++i) start = up(start, -1);
        start = up(start);
        int unsupported_run{};
        for (int i = 0; i < n; ++i) {
            const auto here = start.relative(dir, i);
            if (!g.open(here)) return true;
            if (view.at(up(here, -1)).solid) unsupported_run = 0;
            else if (++unsupported_run > 2) return true;
        }
        for (int i = 0; i < n; ++i) g.log(start.relative(dir, i), contracts::offset(dir).dx ? 'x' : 'z');
        for (const auto& d : log) d(g);
        return true;
    };
}
} // namespace

Action Compiler::woodland(std::string_view id, const Json& data, const Mask& mask, int depth) const {
    if (id == "minecraft:vegetation_patch" || id == "minecraft:waterlogged_vegetation_patch")
        return vegetation(*this, data, mask, depth, id == "minecraft:waterlogged_vegetation_patch");
    if (id == "minecraft:root_system") return system(*this, data, mask, depth);
    if (id == "minecraft:fallen_tree" && plan.release == "1.21.8") return fallen(*this, data, mask, depth);
    return {};
}
} // namespace circuit::server::features
