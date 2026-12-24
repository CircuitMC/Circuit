// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_trees.hpp"
#include <circuit/gameplay/block_registry.hpp>

namespace circuit::server::features {
namespace trees {
namespace {

bool flag_or(const Json& data, std::string_view key) {
    if (!data.find(key)) return false;
    const auto& v = field(data, key);
    if (v.kind() != Kind::boolean) unsupported(key);
    return v.as_bool();
}

Size minimum(const Json& node) {
    const auto& id = text(node, "type");
    const bool three = id == "minecraft:three_layers_feature_size";
    if (!three && id != "minecraft:two_layers_feature_size") unsupported(id);
    const auto count = 1u + bool(node.find("limit")) + bool(node.find("lower_size")) +
                       bool(node.find("upper_size")) + bool(node.find("min_clipped_height"));
    fields(node, count + (three ? bool(node.find("middle_size")) + bool(node.find("upper_limit")) : 0));
    return {param(node, "limit", 1, 81), param(node, "lower_size", 0),
            three ? param(node, "middle_size", 1) : 0, param(node, "upper_size", 1),
            three ? param(node, "upper_limit", 1, 80) : -1, param(node, "min_clipped_height", -1, 80)};
}

void materials(Tree& t, Materials& table) {
    for (Slot v = 0; v < t.trunk.values.size(); ++v) {
        if (t.trunk.values[v]) {
            if (!v || table[v].air || table[v].leaves || table[v].fluid()) unsupported("tree trunk material");
            const auto props = gameplay::registry::properties(table[v].raw);
            if (std::ranges::find(props, "axis", &gameplay::registry::Property::first) != props.end()) {
                const auto x = table.alter(v, "axis", "x");
                const auto z = table.alter(v, "axis", "z");
                t.axes[v] = {x, z};
            } else if (t.stem.kind == Stem::fancy || t.stem.kind == Stem::cherry) unsupported("tree axis");
            table.logs.set(v);
            if (const auto a = t.axes.find(v); a != t.axes.end())
                for (auto axis : a->second) table.logs.set(axis);
        }
        if (!t.foliage.values[v] || !table[v].leaves) continue;
        const auto wet = table.alter(v, "waterlogged", "true");
        t.wet[v] = wet;
        for (Slot leaf : {v, wet}) {
            if (table.distance.contains(leaf)) continue;
            std::array<Slot, 8> states{};
            for (int i = 1; i <= 7; ++i) states[i] = table.alter(leaf, "distance", std::to_string(i));
            for (int i = 1; i <= 7; ++i) table.distance[states[i]] = states;
        }
    }
}

} // namespace

// Decorators walk a layer in the order of a hash table with chained
// buckets, not in the order of placement. Fitted to the vines of swamp trees
// in frozen official worlds whose trunk and leaves already matched. The plants
// of a moss patch follow the same order (meal_moss, recorded).
void scatter(std::vector<Site>& cells) {
    std::uint32_t buckets = 16;
    while (cells.size() * 4 > buckets * std::size_t{3}) buckets *= 2;
    const auto bucket = [mask = buckets - 1](Site p) {
        const auto h = (static_cast<std::uint32_t>(p.y) + static_cast<std::uint32_t>(p.z) * 31) * 31 +
                       static_cast<std::uint32_t>(p.x);
        return (h ^ (h >> 16)) & mask;
    };
    std::ranges::stable_sort(cells, {}, bucket);
}

bool Growth::open(Site p) const {
    if (!view.inside(p)) return false;
    const auto& m = view.at(p);
    return free(m) || tree.stem.through.contains(m.name);
}

bool Growth::log(Site p, char axis) {
    if (!open(p)) return false;
    Slot v = tree.trunk(rng, p);
    if (axis != 'y') {
        const auto it = tree.axes.find(v);
        if (it != tree.axes.end()) v = it->second[axis == 'z'];
    }
    if (!view.put(p, v)) return false;
    logs.push_back(p);
    return true;
}

void Growth::earth(Site p) {
    const auto name = view.at(p).name;
    if (tree.force || !soil(name) || name == "grass_block" || name == "mycelium")
        view.put(p, tree.dirt(rng, p));
}

bool Growth::leaf(Site p) {
    if (!view.inside(p) || !free(view.at(p))) return false;
    Slot v = tree.foliage(rng, p);
    if (view.at(p).water) {
        if (const auto it = tree.wet.find(v); it != tree.wet.end()) v = it->second;
    }
    if (!view.put(p, v)) return false;
    leaves.push_back(p);
    return true;
}

bool Tree::plant(Window& view, Site p, Stream& random) const {
    const auto first = random.below(stem.spread + 1);
    const int height = stem.base + first + random.below(stem.extra + 1);
    const int h = cap.height ? cap.height(random) : 0;
    const int depth = cap.kind == Form::spruce ? std::max(4, height - h) : h;
    int radius = cap.radius(random);
    if (cap.kind == Form::pine) radius += random.below(std::max(height - depth + 1, 1));
    const Site base = up(p, lift ? lift(random) : 0);
    if (!view.inside(up(p, -1)) || !view.inside(up(base, height + 1))) return false;
    Growth growth{*this, view, random, base, height, radius, depth};
    // Resolve all clearance, clipping and rooting before writing dirt.
    for (int y = 0; y <= height + 1; ++y) {
        const int r = size.margin(height, y);
        bool clear_row = true;
        for (int x = -r; clear_row && x <= r; ++x)
            for (int z = -r; z <= r; ++z) {
                view.consume();
                const Site at = shift(base, x, y, z);
                const auto name = view.at(at).name;
                if ((!growth.open(at) && !name.ends_with("_log") && !name.ends_with("_wood")) ||
                    (!ignore && name == "vine")) {
                    clear_row = false;
                    break;
                }
            }
        if (clear_row) continue;
        if (size.clipped < 0 || y - 2 < size.clipped) return false;
        growth.height = y - 2;
        break;
    }
    if (root && !root(growth, p)) return false;
    growth.trunk();
    for (auto tip : growth.tips) growth.crown(tip);
    if (growth.logs.empty() && growth.leaves.empty()) return false;
    if (!decorators.empty()) {
        const auto ordered = [official = view.plan.official](auto& list) {
            if (official) scatter(list);
            std::stable_sort(list.begin(), list.end(), [](Site a, Site b) { return a.y < b.y; });
        };
        ordered(growth.logs);
        ordered(growth.leaves);
        ordered(growth.roots);
        for (const auto& run : decorators) run(growth);
    }
    return true;
}

} // namespace trees

Action Compiler::forest(std::string_view id, const Json& data, const Mask& eligible, int depth) const {
    using namespace trees;
    if (id != "minecraft:tree") return {};
    fields(data, 7u + bool(data.find("force_dirt")) + bool(data.find("ignore_vines")) + bool(data.find("root_placer")));
    auto t = std::make_shared<Tree>();
    t->trunk = palette(field(data, "trunk_provider"));
    t->foliage = palette(field(data, "foliage_provider"));
    t->dirt = palette(field(data, "dirt_provider"));
    t->stem = branch(*this, field(data, "trunk_placer"));
    t->cap = crown(field(data, "foliage_placer"));
    t->size = minimum(field(data, "minimum_size"));
    t->force = flag_or(data, "force_dirt");
    t->ignore = flag_or(data, "ignore_vines");
    materials(*t, plan.materials);
    // Trees grow over small flowers as well (tree_flower_reach).
    if (const auto* over = plan.official ? packs.tag("block", "minecraft:replaceable_by_trees") : nullptr)
        for (const auto& name : *over)
            if (const auto block = gameplay::registry::find_block(plan.release, name)) plan.yields.insert(gameplay::registry::game_name(*block));
    if (data.find("root_placer")) {
        const auto& r = field(data, "root_placer");
        t->lift = provider(field(r, "trunk_offset_y"), 0, 64);
        t->root = roots(*this, r);
    }
    const auto& extras = field(data, "decorators");
    if (extras.kind() != Kind::array || extras.items().size() > 64) unsupported("tree decorators");
    for (const auto& entry : extras.items()) t->decorators.push_back(decoration(*this, entry, eligible, depth));
    return [tree = std::move(t)](Window& view, Site site, Stream& stream) { return tree->plant(view, site, stream); };
}

} // namespace circuit::server::features
