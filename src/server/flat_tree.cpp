// SPDX-License-Identifier: AGPL-3.0-only
#include "flat_tree.hpp"
#include <circuit/auth/json.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>
#include <span>

namespace circuit::server {
namespace {
using auth::Json;
using Kind = Json::Kind;

[[noreturn]] void unsupported(std::string_view field) {
    throw std::invalid_argument("unsupported flat tree " + std::string(field));
}

const Json& member(const Json& obj, std::string_view key, Kind kind) {
    const auto* item = obj.find(key);
    if (!item || item->kind() != kind ||
        std::ranges::count_if(obj.members(), [&](const auto& v) { return v.first == key; }) != 1)
        unsupported(key);
    return *item;
}

const Json& object(const Json& obj, std::string_view key, std::size_t size) {
    const auto& value = member(obj, key, Kind::object);
    if (value.members().size() != size) unsupported(key);
    return value;
}

void expect(const Json& obj, std::string_view key, std::string_view value) {
    if (member(obj, key, Kind::string).as_string() != value) unsupported(key);
}

int count(const Json& obj, std::string_view key) {
    const double v = member(obj, key, Kind::number).as_number();
    if (!(v >= 0. && v <= 32. && std::trunc(v) == v)) unsupported(key);
    return static_cast<int>(v);
}

Json resource(const data::DataPacks& packs, std::string_view kind, std::string_view id) {
    const auto* table = packs.resources(kind);
    if (!table) unsupported(kind);
    const auto it = table->find(std::string(id));
    if (it == table->end()) unsupported(id);
    const auto value = Json::parse(it->second);
    if (!value || value->kind() != Kind::object) unsupported(id);
    return *value;
}

const Json& provider(const Json& config, std::string_view name, std::size_t fields) {
    const auto& provider = object(config, name, 2);
    expect(provider, "type", "minecraft:simple_state_provider");
    return object(provider, "state", fields);
}

std::int32_t attempts(double value) {
    if (!(value >= 0. && value <= gameplay::FlatTree::max_attempts && std::trunc(value) == value))
        unsupported("placement count");
    return static_cast<std::int32_t>(value);
}

// Expand a uniform interval into the same ordered representation used
// for weighted constants. Selection consumes one draw per source column.
std::int32_t read_count(const Json& modifier, std::vector<gameplay::FlatTree::Count>& choices) {
    const auto* count = modifier.find("count");
    if (!count) unsupported("placement count");
    if (count->kind() == Kind::number) return attempts(count->as_number());
    if (count->kind() != Kind::object) unsupported("placement count provider");
    const auto& type = member(*count, "type", Kind::string).as_string();
    if (type == "minecraft:uniform" && count->members().size() == 3) {
        const auto lo = attempts(member(*count, "min_inclusive", Kind::number).as_number());
        const auto hi = attempts(member(*count, "max_inclusive", Kind::number).as_number());
        if (lo > hi) unsupported("empty count interval");
        for (auto n = lo; n <= hi; ++n) choices.push_back({n, 1});
        return hi;
    }
    if (type != "minecraft:weighted_list" || count->members().size() != 2) unsupported("placement count provider");
    const auto& entries = member(*count, "distribution", Kind::array).items();
    if (entries.empty() || entries.size() > gameplay::FlatTree::max_choices) unsupported("count distribution size");
    std::int32_t total = 0, maximum = 0;
    for (const auto& entry : entries) {
        if (entry.kind() != Kind::object || entry.members().size() != 2) unsupported("weighted count entry");
        const auto value = attempts(member(entry, "data", Kind::number).as_number());
        const double weight = member(entry, "weight", Kind::number).as_number();
        if (!(weight >= 1. && weight <= std::numeric_limits<std::int32_t>::max() - total &&
              std::trunc(weight) == weight)) unsupported("count distribution weight");
        total += static_cast<std::int32_t>(weight);
        choices.push_back({value, static_cast<std::int32_t>(weight)});
        maximum = std::max(maximum, value);
    }
    return maximum;
}
// This preset accepts only ordinary saplings with identical substrate
// checks. A different block or an offset would use a different site.
void sapling(const Json& filter) {
    if (filter.members().size() != 2) unsupported("sapling filter");
    const auto& check = object(filter, "predicate", 2);
    expect(check, "type", "minecraft:would_survive");
    const auto& state = member(check, "state", Kind::object);
    const auto& name = member(state, "Name", Kind::string).as_string();
    if (name != "minecraft:birch_sapling" && name != "minecraft:oak_sapling" &&
        name != "minecraft:spruce_sapling" && name != "minecraft:dark_oak_sapling" &&
        name != "minecraft:acacia_sapling" && name != "minecraft:jungle_sapling" &&
        name != "minecraft:cherry_sapling" && name != "minecraft:pale_oak_sapling")
        unsupported("sapling state");
    if (state.members().size() == 1) return;
    if (state.members().size() != 2) unsupported("sapling fields");
    const auto& stage = member(object(state, "Properties", 1), "stage", Kind::string).as_string();
    if (stage != "0" && stage != "1") unsupported("sapling stage");
}

gameplay::FlatTree read_feature(const Json& defined, gameplay::TreeSoil& soil) {
    if (defined.members().size() != 2) unsupported("configured feature");
    expect(defined, "type", "minecraft:tree");
    const auto& config = object(defined, "config", 9);
    if (!member(config, "decorators", Kind::array).items().empty()) unsupported("tree decorators");
    soil.force_dirt = member(config, "force_dirt", Kind::boolean).as_bool();
    // Neither the supported ground palettes nor straight trees contain vines.
    (void)member(config, "ignore_vines", Kind::boolean);
    const auto& size = object(config, "minimum_size", 4);
    expect(size, "type", "minecraft:two_layers_feature_size");
    if (count(size, "limit") != 1 || count(size, "lower_size") || count(size, "upper_size") != 1)
        unsupported("minimum_size");
    const auto& trunk = object(config, "trunk_placer", 4);
    expect(trunk, "type", "minecraft:straight_trunk_placer");
    const auto& crown = object(config, "foliage_placer", 4);
    const bool blob = member(crown, "type", Kind::string).as_string() == "minecraft:blob_foliage_placer";
    if (blob) {
        if (count(crown, "radius") != 2 || count(crown, "height") != 3) unsupported("blob crown geometry");
    } else expect(crown, "type", "minecraft:fancy_foliage_placer");
    if (count(crown, "offset")) unsupported("crown offset");
    expect(provider(config, "dirt_provider", 1), "Name", "minecraft:dirt");
    const auto& log = provider(config, "trunk_provider", 2);
    expect(object(log, "Properties", 1), "axis", "y");
    const auto& leaf = provider(config, "foliage_provider", 2);
    const auto& properties = object(leaf, "Properties", 3);
    expect(properties, "distance", "7");
    expect(properties, "persistent", "false");
    expect(properties, "waterlogged", "false");
    return {member(log, "Name", Kind::string).as_string(), member(leaf, "Name", Kind::string).as_string(),
            count(trunk, "base_height"), count(crown, "radius"), count(crown, "height"),
            count(trunk, "height_rand_a"), count(trunk, "height_rand_b"), false, blob};
}
// A selector references placed features. A child's optional survival
// check happens after the selector draw and does not retry the fallback.
const Json& field(const Json& obj, std::string_view key) {
    const auto* item = obj.find(key);
    if (!item || std::ranges::count_if(obj.members(), [&](const auto& v) { return v.first == key; }) != 1)
        unsupported(key);
    return *item;
}

gameplay::TreeSelector read_selector(const data::DataPacks& packs, const Json& defined) {
    if (defined.members().size() != 2) unsupported("selector fields");
    using Selector = gameplay::TreeSelector;
    Selector result;
    const auto add = [&](const Json& child, float chance = 0.f) {
        if (result.entries.size() == Selector::max_entries) unsupported("selector length");
        const auto placed = child.kind() == Kind::string
            ? resource(packs, "worldgen/placed_feature", child.as_string()) : child;
        if (placed.kind() != Kind::object || placed.members().size() != 2) unsupported("child placement");
        const auto& modifiers = member(placed, "placement", Kind::array).items();
        gameplay::TreeSoil soil;
        if (!modifiers.empty()) {
            if (modifiers.size() != 1 || modifiers.front().kind() != Kind::object) unsupported("child modifier");
            expect(modifiers.front(), "type", "minecraft:block_predicate_filter");
            sapling(modifiers.front());
            soil.require_sapling = true;
        }
        const auto& reference = field(placed, "feature");
        const auto config = reference.kind() == Kind::string
            ? resource(packs, "worldgen/configured_feature", reference.as_string()) : reference;
        if (config.kind() != Kind::object) unsupported("child configuration");
        auto tree = read_feature(config, soil);
        result.entries.push_back({std::move(tree), soil, chance});
    };
    const auto& type = member(defined, "type", Kind::string).as_string();
    if (type == "minecraft:simple_random_selector") {
        result.kind = Selector::Kind::uniform;
        const auto& list = member(object(defined, "config", 1), "features", Kind::array).items();
        if (list.empty()) unsupported("empty selector");
        for (const auto& item : list) {
            if (item.kind() != list.front().kind()) unsupported("mixed selector list");
            add(item);
        }
    } else if (type == "minecraft:random_boolean_selector") {
        result.kind = Selector::Kind::either;
        const auto& config = object(defined, "config", 2);
        add(field(config, "feature_true"));
        add(field(config, "feature_false"));
    } else if (type == "minecraft:random_selector") {
        result.kind = Selector::Kind::ordered;
        const auto& config = object(defined, "config", 2);
        for (const auto& item : member(config, "features", Kind::array).items()) {
            if (item.kind() != Kind::object || item.members().size() != 2) unsupported("selector entry");
            const auto chance = member(item, "chance", Kind::number).as_number();
            if (!(chance >= 0. && chance <= 1.)) unsupported("selector chance");
            add(field(item, "feature"), static_cast<float>(chance));
        }
        add(field(config, "default"));
    } else unsupported("configured feature");
    return result;
}

TreePlacement parse(const data::DataPacks& packs, std::string_view id, bool allow_selector) {
    const auto placed = resource(packs, "worldgen/placed_feature", id);
    std::span<const Json> placement = member(placed, "placement", Kind::array).items();
    bool filtered = false;
    if (!placement.empty() && placement.back().kind() == Kind::object && placement.back().members().size() == 1 &&
        member(placement.back(), "type", Kind::string).as_string() == "minecraft:biome") {
        filtered = true;
        placement = placement.first(placement.size() - 1);
    }
    gameplay::TreeSoil soil;
    if (!placement.empty() && placement.back().kind() == Kind::object &&
        member(placement.back(), "type", Kind::string).as_string() == "minecraft:block_predicate_filter") {
        sapling(placement.back());
        soil.require_sapling = true;
        placement = placement.first(placement.size() - 1);
    }
    if (placed.members().size() != 2 || placement.empty() || placement.size() > 4 ||
        placement.back().kind() != Kind::object || placement.back().members().size() != 2)
        unsupported("placement modifiers");
    expect(placement.back(), "type", "minecraft:heightmap");
    const auto& height = member(placement.back(), "heightmap", Kind::string).as_string();
    const bool floor = height == "OCEAN_FLOOR_WG";
    if (!floor && height != "WORLD_SURFACE_WG") unsupported("heightmap");
    placement = placement.first(placement.size() - 1);
    std::optional<std::int32_t> max_depth;
    if (!placement.empty() && placement.back().kind() == Kind::object &&
        member(placement.back(), "type", Kind::string).as_string() == "minecraft:surface_water_depth_filter") {
        const auto& depth = placement.back();
        const double limit = member(depth, "max_water_depth", Kind::number).as_number();
        if (depth.members().size() != 2 || !(limit >= 0. && limit <= std::numeric_limits<std::int32_t>::max() &&
                                            std::trunc(limit) == limit)) unsupported("surface water depth");
        max_depth = static_cast<std::int32_t>(limit);
        placement = placement.first(placement.size() - 1);
    }
    if (placement.size() > 2) unsupported("placement order");
    std::int32_t rarity{}, attempts{1};
    std::vector<gameplay::FlatTree::Count> choices;
    bool square = false;
    for (std::size_t i = 0; i < placement.size(); ++i) {
        const auto& modifier = placement[i];
        if (modifier.kind() != Kind::object) unsupported("placement modifier");
        const auto& type = member(modifier, "type", Kind::string).as_string();
        if (type == "minecraft:rarity_filter" && i == 0 && modifier.members().size() == 2) {
            const double chance = member(modifier, "chance", Kind::number).as_number();
            if (!(chance >= 1. && chance <= std::numeric_limits<std::int32_t>::max() &&
                  std::trunc(chance) == chance)) unsupported("rarity filter chance");
            rarity = static_cast<std::int32_t>(chance);
        } else if (type == "minecraft:count" && i == 0 && placement.size() == 2 &&
                   modifier.members().size() == 2) {
            attempts = read_count(modifier, choices);
        } else if (type == "minecraft:in_square" && !square && modifier.members().size() == 1) {
            square = true;
        } else unsupported("placement order");
    }
    const auto& name = member(placed, "feature", Kind::string).as_string();
    const auto configured = resource(packs, "worldgen/configured_feature", name);
    std::optional<gameplay::TreeSelector> selector;
    gameplay::FlatTree tree;
    if (allow_selector && member(configured, "type", Kind::string).as_string() != "minecraft:tree") {
        selector = read_selector(packs, configured);
        tree = selector->entries.front().tree;
    } else tree = read_feature(configured, soil);
    tree.in_square = square;
    tree.rarity = rarity;
    tree.attempts = attempts;
    tree.choices = std::move(choices);
    return TreePlacement{std::move(tree), filtered, floor, max_depth, soil, std::move(selector)};
}
} // namespace

std::expected<TreePlacement, std::string> read_tree_placement(
    const data::DataPacks& packs, std::string_view placed_feature) {
    try {
        return parse(packs, placed_feature, true);
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

std::expected<gameplay::FlatTree, std::string> read_flat_tree(const data::DataPacks& packs, std::string_view biome) {
    try {
        const auto definition = resource(packs, "worldgen/biome", biome);
        const auto& steps = member(definition, "features", Kind::array).items();
        // Flat worlds still require an otherwise empty decoration stack.
        constexpr std::size_t vegetation = 9;
        if (steps.size() <= vegetation || steps.size() > 11) unsupported("decoration steps");
        for (std::size_t i = 0; i < steps.size(); ++i) {
            if (steps[i].kind() != Kind::array) unsupported("decoration stack");
            if (steps[i].items().size() != (i == vegetation ? 1u : 0u)) unsupported("decoration stack");
        }
        const auto& entry = steps[vegetation].items().front();
        if (entry.kind() != Kind::string) unsupported("placed feature reference");
        return parse(packs, entry.as_string(), false).tree;
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}
} // namespace circuit::server
