// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_trees.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <set>

namespace circuit::server::features::trees {
namespace {
struct Mangrove {
    State root, muddy, carpet;
    std::map<Slot, Slot> wet;
    Names through, mud;
    int width{}, length{};
    float skew{}, cover{};

    void waterlog(Materials& table, const State& state) {
        for (Slot v = 0; v < state.values.size(); ++v) {
            if (!state.values[v]) continue;
            const auto props = gameplay::registry::properties(table[v].raw);
            if (std::ranges::find(props, "waterlogged", &gameplay::registry::Property::first) == props.end()) continue;
            wet[v] = table.alter(v, "waterlogged", "true");
        }
    }

    bool grow(Growth& g, Site source) const {
        const auto valid = [&](Site p) {
            if (!g.view.inside(p)) return false;
            const auto& m = g.view.at(p);
            return clear(m) || through.contains(m.name) || mud.contains(m.name);
        };
        std::vector<Site> points;
        std::set<Site> seen;
        auto add = [&](Site p) {
            if (seen.insert(p).second) points.push_back(p);
        };
        for (Site p = source; p.y < g.base.y; p = up(p))
            if (!valid(p)) return false;
        add(up(g.base, -1));
        // Plan all four supports before committing any block. A root
        // reaching the length limit in open air rejects the whole tree.
        for (const auto dir : sides) {
            int used{};
            const auto descend = [&](auto&& self, Site p, int distance, int n) -> bool {
                g.view.consume();
                if (!g.view.inside(p)) return false;
                if (!valid(p) || seen.contains(p)) return true;
                if (n >= length || ++used > length) return false;
                add(p);
                if (distance >= width) return self(self, up(p, -1), distance, n + 1);
                if (distance > width - 3 && g.rng.unit() < skew) {
                    return self(self, up(p, -1), distance, n + 1) &&
                           self(self, up(p.relative(dir), -1), distance + 1, n + 1);
                }
                if (g.rng.unit() < skew) return self(self, up(p, -1), distance, n + 1);
                if (g.rng.below(2)) return self(self, p.relative(dir), distance + 1, n + 1);
                return self(self, up(p, -1), distance, n + 1);
            };
            if (!descend(descend, g.base.relative(dir), 1, 0)) return false;
        }
        const auto set = [&](Site p, const State& material) {
            Slot v = material(g.rng, p);
            if (g.view.at(p).water)
                if (auto it = wet.find(v); it != wet.end()) v = it->second;
            g.view.put(p, v);
        };
        for (const auto& p : points) {
            if (!valid(p)) continue;
            const bool buried = mud.contains(g.view.at(p).name);
            set(p, buried ? muddy : root);
            g.roots.push_back(p);
            if (buried || !carpet.sample || g.rng.unit() >= cover) continue;
            auto above = up(p);
            if (g.view.at(above).air && !seen.contains(above) && above != g.base)
                set(above, carpet);
        }
        return true;
    }
};
} // namespace

Root roots(const Compiler& c, const Json& node) {
    expect(node, "type", "minecraft:mangrove_root_placer");
    fields(node, 4u + bool(node.find("above_root_placement")));
    auto spec = std::make_shared<Mangrove>();
    auto& m = *spec;
    m.root = c.palette(field(node, "root_provider"));
    const auto& p = object(node, "mangrove_root_placement", 6);
    m.muddy = c.palette(field(p, "muddy_roots_provider"));
    m.through = c.names(field(p, "can_grow_through"));
    m.mud = c.names(field(p, "muddy_roots_in"));
    m.width = integer(p, "max_root_width", 1, 12);
    m.length = integer(p, "max_root_length", 1, 64);
    m.skew = chance(p, "random_skew_chance");
    if (node.find("above_root_placement")) {
        const auto& a = object(node, "above_root_placement", 2);
        m.carpet = c.palette(field(a, "above_root_provider"));
        m.cover = chance(a, "above_root_placement_chance");
        m.waterlog(c.plan.materials, m.carpet);
    }
    m.waterlog(c.plan.materials, m.root);
    m.waterlog(c.plan.materials, m.muddy);
    return [spec = std::move(spec)](Growth& g, Site p) { return spec->grow(g, p); };
}
} // namespace circuit::server::features::trees
