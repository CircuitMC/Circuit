// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_program.hpp"
#include "density_json.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <set>

namespace circuit::server::features {
namespace {
using namespace density_json;
using contracts::Direction;

bool dirt(std::string_view name) {
    return name == "grass_block" || name == "dirt" || name == "coarse_dirt" || name == "rooted_dirt" ||
           name == "mycelium" || name == "podzol" || name == "mud" || name == "muddy_mangrove_roots" ||
           name == "moss_block" || name == "pale_moss_block";
}

bool sand(std::string_view name) { return name == "sand" || name == "red_sand"; }

} // namespace

Direction direction(std::string_view name) {
    constexpr std::array<std::string_view, 6> names{"down", "up", "north", "south", "west", "east"};
    const auto it = std::ranges::find(names, name);
    if (it == names.end()) unsupported("placement direction");
    return contracts::all_directions[it - names.begin()];
}

Site position(const Json& entry, int limit) {
    if (entry.kind() != Kind::array || entry.items().size() != 3) unsupported("feature position");
    const auto axis = [&](int i) {
        const auto& value = entry.items()[i];
        const auto n = value.as_number();
        if (value.kind() != Kind::number || n < -limit || n > limit || std::trunc(n) != n)
            unsupported("placement coordinate");
        return static_cast<int>(n);
    };
    return {axis(0), axis(1), axis(2)};
}

bool survives(Window& view, Site pos, std::string_view name) {
    const auto floor = pos.relative(Direction::down);
    const auto& base = view.at(floor);
    if (name == "small_dripleaf")
        return base.name == "clay" || base.name == "moss_block" || (view.at(pos).water && dirt(base.name));
    if (name == "azalea" || name == "flowering_azalea") return dirt(base.name) || base.name == "clay";
    if (name == "sugar_cane") {
        if (base.name == name) return true;
        if (!dirt(base.name) && !sand(base.name)) return false;
        for (auto face : contracts::horizontal_directions) {
            const auto& near = view.at(floor.relative(face));
            if (near.water || near.name == "frosted_ice") return true;
        }
        return false;
    }
    if (name == "cactus") {
        if (!sand(base.name) && base.name != name) return false;
        for (auto face : contracts::horizontal_directions) {
            const auto& near = view.at(pos.relative(face));
            if (near.solid || near.lava) return false;
        }
        return !view.at(pos.relative(Direction::up)).fluid();
    }
    // The plant reports (collision/plants-*.txt) distinguish a sturdy top
    // from one that holds a torch, and change farmland for dry plants in 1.21.5.
    if (name == "leaf_litter") return gameplay::registry::sturdy_face(base.raw, Direction::up, view.plan.release);
    if (name == "cactus_flower")
        return base.name == "farmland" || base.name == "cactus" ||
               gameplay::registry::supports_middle(base.raw, Direction::up, view.plan.release);
    if (name == "dead_bush" || name == "short_dry_grass" || name == "tall_dry_grass")
        return sand(base.name) || base.name == "suspicious_sand" || dirt(base.name) ||
               (base.name == "farmland" && view.plan.release != "1.21.4") || base.name == "terracotta" ||
               (base.name.ends_with("_terracotta") && !base.name.ends_with("glazed_terracotta"));
    if (name == "mangrove_propagule" && base.name == "clay") return true;
    if (name == "lily_pad") return (base.water || base.name == "ice") && !view.at(pos).fluid();
    if (name == "crimson_roots" || name == "warped_roots" || name == "nether_sprouts" ||
        name == "crimson_fungus" || name == "warped_fungus")
        return base.name.ends_with("_nylium") || base.name == "soul_soil" || dirt(base.name) ||
               (name.ends_with("_fungus") && base.name == "mycelium");
    if (name == "seagrass" || name == "kelp" || name == "tall_seagrass" || name == "sea_pickle")
        return base.solid && base.name != "magma_block" && view.at(pos).water;
    if (name == "bamboo" || name == "bamboo_sapling")
        return dirt(base.name) || sand(base.name) || base.name == "gravel" || base.name.starts_with("bamboo");
    if (name == "sweet_berry_bush") return dirt(base.name) || base.name == "farmland";
    if (name == "brown_mushroom" || name == "red_mushroom")
        return base.name == "mycelium" || base.name == "podzol" || base.name.ends_with("_nylium") ||
               (base.solid && view.top(pos, Surface::motion) > pos.y);
    if (name == "wither_rose" && (base.name == "netherrack" || base.name == "soul_sand" ||
                                 base.name == "soul_soil")) return true;
    if (name == "cave_vines" || name == "cave_vines_plant" || name == "weeping_vines" ||
        name == "weeping_vines_plant" || name == "hanging_roots") {
        const auto& ceiling = view.at(pos.relative(Direction::up));
        return ceiling.solid || ceiling.name == name || ceiling.name == "weeping_vines_plant" ||
               ceiling.name == "cave_vines_plant";
    }
    return dirt(base.name) || base.name == "farmland";
}

Predicate Compiler::predicate(const Json& node, int depth) const {
    if (depth > 16) unsupported("placement predicate depth");
    const auto& id = text(node, "type");
    std::size_t n = node.members().size();
    const bool shifted = node.find("offset");
    const auto delta = shifted ? position(field(node, "offset"), 16) : Site{};
    if (shifted) --n;
    Predicate check;
    if (id == "minecraft:true" && n == 1) {
        check = [](Window&, Site) { return true; };
    } else if (id == "minecraft:all_of" || id == "minecraft:any_of") {
        const auto& list = field(node, "predicates");
        if (n != 2 || list.kind() != Kind::array || list.items().size() > 64) unsupported("placement predicate group");
        std::vector<Predicate> members;
        for (const auto& entry : list.items()) members.push_back(predicate(entry, depth + 1));
        check = [all = id.ends_with(":all_of"), members = std::move(members)](Window& view, Site pos) {
            for (const auto& test : members) if (test(view, pos) != all) return !all;
            return all;
        };
    } else if (id == "minecraft:not" && n == 2) {
        check = [test = predicate(field(node, "predicate"), depth + 1)](Window& view, Site pos) {
            return !test(view, pos);
        };
    } else if (id == "minecraft:matching_blocks" || id == "minecraft:matching_block_tag") {
        if (n != 2) unsupported("block predicate fields");
        const auto& values = field(node, id == "minecraft:matching_blocks" ? "blocks" : "tag");
        auto set = names(values, id == "minecraft:matching_block_tag");
        check = [set = std::move(set)](Window& view, Site pos) { return set.contains(view.at(pos).name); };
    } else if (id == "minecraft:matching_fluids" && n == 2) {
        const auto& entries = field(node, "fluids");
        std::uint8_t bits{};
        const auto add = [&](const Json& v) {
            if (v.kind() != Kind::string) unsupported("matching fluid");
            const auto& name = v.as_string();
            if (name == "minecraft:water") bits |= 1;
            else if (name == "minecraft:lava") bits |= 2;
            else if (name == "minecraft:empty") bits |= 4;
            else if (name != "minecraft:flowing_water" && name != "minecraft:flowing_lava")
                unsupported("placement fluid");
        };
        if (entries.kind() == Kind::array) {
            for (const auto& v : entries.items()) add(v);
        } else add(entries);
        check = [bits](Window& view, Site pos) {
            const auto& m = view.at(pos);
            return bool(bits & (m.water ? 1 : m.lava ? 2 : 4));
        };
    } else if (id == "minecraft:would_survive" && n == 2) {
        const auto name = plan.materials[state(field(node, "state"))].name;
        if (!(name.ends_with("_sapling") || name == "sugar_cane" || name == "cactus" ||
              name == "mangrove_propagule" || name == "firefly_bush")) unsupported("feature survival predicate");
        check = [name](Window& view, Site pos) { return survives(view, pos, name); };
    } else if (id == "minecraft:inside_world_bounds" && n == 1) {
        check = [](Window& view, Site pos) { return view.inside(pos); };
    } else if (id == "minecraft:solid" && n == 1) {
        check = [](Window& view, Site pos) { return view.at(pos).solid; };
    } else if (id == "minecraft:replaceable" && n == 1) {
        check = [](Window& view, Site pos) { return view.at(pos).replaceable; };
    } else if (id == "minecraft:has_sturdy_face" && n == 2) {
        check = [face = direction(text(node, "direction"))](Window& view, Site pos) {
            return gameplay::registry::sturdy_face(view.at(pos).raw, face, view.plan.release);
        };
    } else unsupported("placement predicate");
    if (!shifted) return check;
    return [delta, check = std::move(check)](Window& view, Site p) {
        return check(view, {p.x + delta.x, p.y + delta.y, p.z + delta.z});
    };
}

Names Compiler::names(const Json& values, bool tag) const {
    Names matches;
    const auto add = [&](std::string_view name) {
        const auto block = gameplay::registry::find_block(plan.release, name);
        if (!block) unsupported("feature target block");
        matches.insert(gameplay::registry::game_name(*block));
    };
    if (values.kind() == Kind::string) {
        auto value = std::string_view(values.as_string());
        if (tag || value.starts_with('#')) {
            if (!tag) value.remove_prefix(1);
            const auto* blocks = packs.tag("block", value);
            if (!blocks || blocks->size() > 4096) unsupported("placement block tag");
            for (const auto& name : *blocks) add(name);
        } else add(value);
    } else if (!tag && values.kind() == Kind::array && values.items().size() <= 4096) {
        for (const auto& value : values.items()) {
            if (value.kind() != Kind::string) unsupported("feature target list");
            add(value.as_string());
        }
    } else unsupported("feature targets");
    return matches;
}
} // namespace circuit::server::features
