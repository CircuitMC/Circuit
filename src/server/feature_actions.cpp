// SPDX-License-Identifier: AGPL-3.0-only
#include "feature_program.hpp"
#include "density_json.hpp"
#include "../gameplay/block_jobs.hpp"
#include <circuit/gameplay/block_registry.hpp>
#include <algorithm>
#include <map>

namespace circuit::server::features {
namespace {
using namespace density_json;
using contracts::Direction;

bool rooted(std::string_view name) {
    constexpr std::array<std::string_view, 46> plants{
        "short_grass", "tall_grass", "fern", "large_fern", "sunflower", "rose_bush", "peony", "lilac",
        "dandelion", "poppy", "allium", "azure_bluet", "oxeye_daisy", "cornflower", "lily_of_the_valley",
        "blue_orchid", "wither_rose", "torchflower", "pitcher_plant", "pink_petals", "bush", "firefly_bush",
        "wildflowers", "leaf_litter", "dead_bush", "seagrass", "tall_seagrass", "brown_mushroom", "red_mushroom",
        "lily_pad", "crimson_roots", "warped_roots", "nether_sprouts", "crimson_fungus", "warped_fungus",
        "sweet_berry_bush", "bamboo", "short_dry_grass", "tall_dry_grass", "mangrove_propagule", "hanging_roots",
        "cactus", "cactus_flower", "sugar_cane", "sea_pickle", "bamboo_sapling"};
    if (name == "small_dripleaf" || name == "azalea" || name == "flowering_azalea") return true;
    return std::ranges::find(plants, name) != plants.end() || name.ends_with("_sapling") ||
           name.ends_with("_tulip") || name.ends_with("_eyeblossom");
}

Action simple(const Compiler& c, const Json& config) {
    const bool update = config.find("schedule_tick");
    if (config.members().size() != 1u + update) unsupported("simple block");
    const bool turn = update && field(config, "schedule_tick").kind() == Kind::boolean && field(config, "schedule_tick").as_bool();
    if (update) flag(config, "schedule_tick", turn);
    auto state = c.palette(field(config, "to_place"));
    StateMask support;
    std::map<Slot, std::pair<Slot, Slot>> plants;
    // Pale moss carpets by the sides that hold a wall (meal_pale_moss), a bit
    // for each of north, south, west and east.
    static constexpr std::array walls{Direction::north, Direction::south, Direction::west, Direction::east};
    static constexpr std::array<std::string_view, 4> wall_names{"north", "south", "west", "east"};
    std::map<Slot, std::array<Slot, 16>> carpets;
    auto& materials = c.plan.materials;
    for (std::size_t i = 0; i < state.values.size(); ++i) {
        if (!state.values[i]) continue;
        const auto name = materials[i].name;
        if (name == "pale_moss_carpet" && c.plan.official) {
            std::array<Slot, 16> shapes{};
            for (std::size_t mask = 0; mask < shapes.size(); ++mask) {
                auto shape = static_cast<Slot>(i);
                for (std::size_t d = 0; d < walls.size(); ++d)
                    shape = materials.alter(shape, wall_names[d], mask >> d & 1 ? "low" : "none");
                shapes[mask] = shape;
            }
            carpets.emplace(static_cast<Slot>(i), shapes);
        }
        if (!rooted(name)) continue;
        support.set(i);
        const auto props = gameplay::registry::properties(materials[i].raw);
        if (std::ranges::find(props, "half", &gameplay::registry::Property::first) == props.end()) continue;
        const auto low = materials.alter(i, "half", "lower");
        const auto high = materials.alter(i, "half", "upper");
        plants.emplace(i, std::pair{low, high});
    }
    // Any block may ask for a turn. One without a job in it gets none here: the
    // turn would change nothing, and a saved world refuses it.
    StateMask turns;
    for (std::size_t i = 0; turn && i < state.values.size(); ++i) {
        if (!state.values[i]) continue;
        const auto& block = materials[i].block;
        if (!block.is(gameplay::BlockType::other) ||
            gameplay::detail::block_job(block, true) != gameplay::detail::BlockJob::none)
            turns.set(i);
    }
    c.plan.turns |= turns.any();
    return [state = std::move(state), plants = std::move(plants), carpets = std::move(carpets), support, turns](Window& view, Site p, Stream& random) {
        const auto slot = state(random, p);
        const auto detail = turns[slot] ? Change::turn : std::uint16_t{};
        if (!view.inside(p)) return false;
        const auto& m = view.plan.materials[slot];
        if (support.test(slot) && !survives(view, p, m.name)) return false;
        if (const auto it = plants.find(slot); it != plants.end()) {
            const auto above = p.relative(Direction::up);
            if (!view.inside(above) || !(m.name == "tall_seagrass" ? view.at(above).water : view.at(above).air ||
                (m.name == "small_dripleaf" && view.at(above).water)))
                return false;
            view.put(p, it->second.first, detail);
            view.put(above, it->second.second);
        } else if (const auto carpet = carpets.find(slot); carpet != carpets.end()) {
            std::size_t mask = 0;
            for (std::size_t d = 0; d < walls.size(); ++d) {
                const auto raw = view.at(p.relative(walls[d])).raw;
                const auto face = contracts::opposite(walls[d]);
                if (gameplay::registry::sturdy_face(raw, face, view.plan.release) || gameplay::registry::face_covered(raw, face)) mask |= std::size_t{1} << d;
            }
            view.put(p, carpet->second[mask], detail);
        } else view.put(p, slot, detail);
        return true;
    };
}

Action column(const Compiler& c, const Json& config) {
    const auto dir = direction(text(config, "direction"));
    const auto& list = field(config, "layers");
    const auto& tip = field(config, "prioritize_tip");
    if (config.members().size() != 4 || list.kind() != Kind::array || list.items().empty() ||
        list.items().size() > 64 || tip.kind() != Kind::boolean) unsupported("column feature");
    struct Layer { Draw height; State state; };
    std::vector<Layer> layers;
    for (const auto& item : list.items()) {
        if (item.kind() != Kind::object || item.members().size() != 2) unsupported("column layer");
        layers.push_back({provider(field(item, "height"), 0, 4096), c.palette(field(item, "provider"))});
    }
    auto allowed = c.predicate(field(config, "allowed_placement"));
    return [dir, tip = tip.as_bool(), layers = std::move(layers), allowed = std::move(allowed)]
           (Window& view, Site p, Stream& random) {
        std::array<int, 64> counts{};
        int total = 0;
        for (std::size_t i = 0; i < layers.size(); ++i) total += counts[i] = layers[i].height(random);
        if (total == 0) return false;
        int length = 0;
        auto scan = p;
        while (length < total) {
            scan = scan.relative(dir);
            if (!view.inside(scan) || !allowed(view, scan)) break;
            ++length;
        }
        int remove = total - length;
        for (std::size_t k = 0; remove && k < layers.size(); ++k) {
            auto& h = counts[tip ? k : layers.size() - 1 - k];
            auto cut = std::min(remove, h);
            h -= cut;
            remove -= cut;
        }
        for (std::size_t i = 0; i < layers.size(); ++i) {
            for (int j = 0; j < counts[i]; ++j) {
                view.put(p, layers[i].state(random, p));
                p = p.relative(dir);
            }
        }
        return true;
    };
}

Action patch(const Compiler& c, const Json& config, const Mask& eligible, int depth) {
    const bool tries = config.find("tries"), width = config.find("xz_spread"), height = config.find("y_spread");
    if (config.members().size() != 1u + tries + width + height) unsupported("patch placement");
    const int count = tries ? integer(config, "tries", 1, 4096) : 128;
    const int xz = width ? integer(config, "xz_spread", 0, 32) : 7;
    const int y = height ? integer(config, "y_spread", 0, 4096) : 3;
    auto place = c.placed(field(config, "feature"), eligible, depth + 1);
    return [count, xz, y, place = std::move(place)](Window& view, Site p, Stream& random) {
        bool changed = false;
        for (int i = 0; i < count; ++i) {
            const auto target = random.offset(p, xz, y);
            changed |= place(view, target, random);
        }
        return changed;
    };
}

Action selector(const Compiler& c, const Json& config, const Mask& eligible, int depth, bool weighted) {
    const auto& choices = field(config, "features");
    if (config.members().size() != 1u + weighted || choices.kind() != Kind::array ||
        (choices.items().empty() && !weighted) || choices.items().size() > 1024) unsupported("feature selector");
    // An equally likely list is a holder set: references or definitions, never both.
    if (!weighted && std::ranges::any_of(choices.items(), [&](const Json& child) {
            return child.kind() != choices.items().front().kind(); })) unsupported("mixed feature list");
    std::vector<std::pair<float, Action>> options;
    for (const auto& option : choices.items()) {
        if (weighted && (option.kind() != Kind::object || option.members().size() != 2)) unsupported("feature choice");
        const auto chance = weighted ? static_cast<float>(number(option, "chance", 0., 1.)) : 0.f;
        options.emplace_back(chance, c.placed(weighted ? field(option, "feature") : option, eligible, depth + 1));
    }
    Action fallback;
    if (weighted) fallback = c.placed(field(config, "default"), eligible, depth + 1);
    return [options = std::move(options), fallback = std::move(fallback)](Window& view, Site p, Stream& random) {
        if (!fallback) return options[random.below(static_cast<int>(options.size()))].second(view, p, random);
        for (const auto& [chance, action] : options)
            if (random.unit() < chance) return action(view, p, random);
        return fallback(view, p, random);
    };
}
} // namespace

Action Compiler::placed(const Json& node, const Mask& eligible, int depth) const {
    if (depth > 18 || ++plan.expanded > 16384) unsupported("nested feature expansion");
    if (node.kind() == Kind::string) return placed(resource("worldgen/placed_feature", node.as_string()), eligible, depth);
    if (node.kind() != Kind::object || node.members().size() != 2) unsupported("placed feature");
    // The biome check needs the identity of a biome's own placed feature. A
    // nested one has none, and no feature of either release asks for it.
    const auto& conditions = field(node, "placement");
    if (depth > 0 && conditions.kind() == Kind::array)
        for (const auto& item : conditions.items())
            if (text(item, "type") == "minecraft:biome") unsupported("biome check below another feature");
    const auto& ref = field(node, "feature");
    auto run = configured(ref.kind() == Kind::string ? resource("worldgen/configured_feature", ref.as_string()) : ref,
                          eligible, depth);
    auto result = modifiers(conditions, eligible, std::move(run));
    return [action = std::move(result)](Window& view, Site p, Stream& random) {
        view.consume();
        return action(view, p, random);
    };
}

Action Compiler::configured(const Json& node, const Mask& eligible, int depth) const {
    if (depth > 18) unsupported("configured feature depth");
    const auto& id = text(node, "type");
    const auto& config = field(node, "config");
    if (node.members().size() != 2 || config.kind() != Kind::object) unsupported("configured feature");
    // A live growth window can read blocks but has no terrain weather or
    // sea level. Check every configured action, including selector children.
    if (!plan.ground && (id == "minecraft:freeze_top_layer" || id == "minecraft:blue_ice" ||
                         id == "minecraft:iceberg" || id == "minecraft:basalt_columns"))
        unsupported("feature requires a terrain profile");
    if (id == "minecraft:no_op" && config.members().empty()) return [](Window&, Site, Stream&) { return false; };
    if (id == "minecraft:simple_block") return simple(*this, config);
    if (id == "minecraft:block_column") return column(*this, config);
    if (id == "minecraft:random_patch" || id == "minecraft:flower" || id == "minecraft:no_bonemeal_flower")
        return patch(*this, config, eligible, depth);
    if (id == "minecraft:simple_random_selector" || id == "minecraft:random_selector")
        return selector(*this, config, eligible, depth, id == "minecraft:random_selector");
    if (id == "minecraft:random_boolean_selector" && config.members().size() == 2) {
        auto yes = placed(field(config, "feature_true"), eligible, depth + 1);
        auto no = placed(field(config, "feature_false"), eligible, depth + 1);
        return [yes = std::move(yes), no = std::move(no)](Window& view, Site p, Stream& random) {
            return (random.below(2) ? yes : no)(view, p, random);
        };
    }
    if (auto run = aquatic(id, config)) return run;
    if (auto run = groves(id, config)) return run;
    if (auto run = fungi(id, config)) return run;
    if (auto run = nether(id, config)) return run;
    if (auto run = sites(id, config)) return run;
    if (auto run = dripstone(id, config)) return run;
    if (auto run = caves(id, config)) return run;
    if (auto run = multiface(id, config)) return run;
    if (auto run = geode(id, config)) return run;
    if (auto run = rooms(id, config)) return run;
    if (auto run = fossils(id, config)) return run;
    if (auto run = icebergs(id, config)) return run;
    if (auto run = sculk(id, config)) return run;
    if (auto run = reefs(id, config)) return run;
    if (auto run = minerals(id, config)) return run;
    if (auto run = surfaces(id, config)) return run;
    if (auto run = woodland(id, config, eligible, depth)) return run;
    if (auto run = forest(id, config, eligible, depth)) return run;
    unsupported(id);
}

} // namespace circuit::server::features
