// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_trees.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <set>

namespace circuit::server::features {
namespace {
using namespace trees;

Action bamboo(const Compiler& c, float probability) {
    auto& table = c.plan.materials;
    const auto earth = c.block("minecraft:podzol");
    const auto large = table.alter(c.block("minecraft:bamboo"), "age", "1");
    const auto stalk = table.alter(large, "leaves", "none");
    const auto small = table.alter(stalk, "leaves", "small");
    const auto full = table.alter(stalk, "leaves", "large");
    const auto tip = table.alter(full, "stage", "1");
    return [probability, earth, stalk, small, full, tip](Window& view, Site p, Stream& random) {
        if (!view.inside(p) || !view.at(p).air || !survives(view, p, "bamboo")) return false;
        const int height = 6 + random.below(12);
        if (random.unit() < probability) {
            const int r = 1 + random.below(4);
            for (int x = -r; x <= r; ++x)
                for (int z = -r; z <= r; ++z) {
                    if (x * x + z * z > r * r) continue;
                    auto q = shift(p, x, 0, z);
                    q.y = view.top(q, Surface::world) - 1;
                    if (soil(view.at(q).name)) view.put(q, earth);
                }
        }
        int n = 0;
        while (n < height && view.inside(up(p, n)) && view.at(up(p, n)).air) ++n;
        for (int y = 0; y < n; ++y) {
            const auto value = n < 3 || y < n - 3 ? stalk : y == n - 3 ? small : y == n - 2 ? full : tip;
            view.put(up(p, y), value);
        }
        return n > 0;
    };
}

Action pile(State state) {
    return [state = std::move(state)](Window& view, Site p, Stream& random) {
        if (p.y < view.plan.shape.min_y + 5) return false;
        const int width = 2 + random.below(2), depth = 2 + random.below(2);
        bool changed{};
        for (int z = -depth; z <= depth; ++z)
            for (int y = 0; y < 2; ++y)
                for (int x = -width; x <= width; ++x) {
                    const float outer = random.unit() * 10.f;
                    const float bound = outer - random.unit() * 6.f;
                    if (x * x + z * z > bound && random.unit() >= .031f) continue;
                    const auto q = shift(p, x, y, z);
                    if (!view.at(q).air) continue;
                    const auto& ground = view.at(up(q, -1));
                    if (ground.name == "dirt_path" ? !random.below(2) : !ground.solid) continue;
                    changed |= view.put(q, state(random, q));
                }
        return changed;
    };
}

Action mushroom(const Compiler& c, const Json& data, bool red) {
    fields(data, 2u + bool(data.find("foliage_radius")));
    const int r = param(data, "foliage_radius", 2);
    auto stem = c.palette(field(data, "stem_provider"));
    auto cap = c.palette(field(data, "cap_provider"));
    std::map<Slot, std::array<Slot, 32>> variants;
    auto& table = c.plan.materials;
    constexpr std::array<std::string_view, 5> keys{"west", "east", "north", "south", "up"};
    for (Slot v = 0; v < cap.values.size(); ++v) {
        if (!cap.values[v] || !table[v].name.ends_with("_mushroom_block")) continue;
        auto& options = variants[v];
        for (int mask = 0; mask < 32; ++mask) {
            auto slot = v;
            for (int j = 0; j < 5; ++j)
                slot = table.alter(slot, keys[j], (mask >> j) & 1 ? "true" : "false");
            options[mask] = slot;
        }
    }
    // What a cap grows over (tree_mushroom_blocks, on both official servers):
    // a tag of the 1.21.8 data pack; before it, all but opaque full blocks.
    std::set<std::string_view> over;
    const bool use_tag = c.plan.official && (!c.plan.biomes.vegetation || c.plan.release == "1.21.8");
    const auto* tag = use_tag ? c.packs.tag("block", "minecraft:replaceable_by_mushrooms") : nullptr;
    if (tag)
        for (const auto& name : *tag)
            if (const auto block = gameplay::registry::find_block(c.plan.release, name)) over.insert(gameplay::registry::game_name(*block));
    return [red, r, official = c.plan.official, tagged = tag != nullptr, over = std::move(over), stem = std::move(stem), cap = std::move(cap),
            variants = std::move(variants)](Window& view, Site p, Stream& random) {
        int h = 4 + random.below(3);
        if (!random.below(12)) h *= 2;
        if (!view.inside(up(p, -1)) || !view.inside(up(p, h + 1))) return false;
        auto base = view.at(up(p, -1)).name;
        if (!soil(base) && !base.ends_with("_nylium")) return false;
        for (int y = 0; y <= h; ++y) {
            // Beside the stem, a brown mushroom needs room from its fifth
            // layer up, however high its cap, and a red one none
            // (tree_mushroom_brown_clear, tree_mushroom_red_clear).
            const int margin = official ? (red || y < 4 ? 0 : r) : y < (red ? h - 3 : h) ? 0 : r;
            for (int x = -margin; x <= margin; ++x)
                for (int z = -margin; z <= margin; ++z) {
                    auto q = shift(p, x, y, z);
                    if (!view.at(q).air && !view.at(q).leaves) return false;
                }
        }
        for (int y = red ? h - 3 : h; y <= h; ++y) {
            const int radius = red && y == h ? r - 1 : r;
            for (int x = -radius; x <= radius; ++x)
                for (int z = -radius; z <= radius; ++z) {
                    const bool edge_x = std::abs(x) == radius, edge_z = std::abs(z) == radius;
                    if (red ? y < h && edge_x == edge_z : edge_x && edge_z) continue;
                    auto q = shift(p, x, y, z);
                    auto v = cap(random, q);
                    if (official) {
                        const auto& old = view.at(q);
                        if (!old.air && !(tagged ? over.contains(old.name) : !gameplay::registry::block(*gameplay::registry::block_of(old.raw)).opaque)) continue;
                    }
                    if (auto it = variants.find(v); it != variants.end()) {
                        const int reach_x = red || edge_z ? r - 1 : r;
                        const int reach_z = red || edge_x ? r - 1 : r;
                        const unsigned mask = int(x <= -reach_x) | int(x >= reach_x) << 1 |
                                              int(z <= -reach_z) << 2 | int(z >= reach_z) << 3 |
                                              int(y >= h - 1) << 4;
                        v = it->second[mask];
                    }
                    view.put(q, v);
                }
        }
        for (int i = 0; i < h; ++i) {
            const auto q = up(p, i);
            view.put(q, stem(random, q));
        }
        return true;
    };
}

Action vines(const Compiler& c) {
    const auto plant = c.block("minecraft:vine");
    constexpr std::array<std::string_view, 5> keys{"up", "north", "south", "west", "east"};
    std::array<Slot, 5> states{};
    for (int i = 0; i < 5; ++i) states[i] = c.plan.materials.alter(plant, keys[i], "true");
    return [states](Window& view, Site p, Stream&) {
        if (!view.at(p).air) return false;
        for (int i = 0; i < 5; ++i) {
            const auto& adjacent = view.at(p.relative(contracts::all_directions[i + 1]));
            if (adjacent.solid && !adjacent.name.ends_with("_slab")) return view.put(p, states[i]);
        }
        return false;
    };
}
} // namespace

Action Compiler::groves(std::string_view id, const Json& data) const {
    if (id == "minecraft:bamboo" && data.members().size() == 1) return bamboo(*this, chance(data));
    if (id == "minecraft:block_pile" && data.members().size() == 1) return pile(palette(field(data, "state_provider")));
    if (id == "minecraft:huge_brown_mushroom" || id == "minecraft:huge_red_mushroom")
        return mushroom(*this, data, id == "minecraft:huge_red_mushroom");
    if (id == "minecraft:vines" && data.members().empty()) return vines(*this);
    return {};
}
} // namespace circuit::server::features
