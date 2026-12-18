// SPDX-License-Identifier: AGPL-3.0-only
#include "flat_tree.hpp"
#include <circuit/auth/json.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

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

gameplay::FlatTree read_feature(const Json& defined) {
    if (defined.members().size() != 2) unsupported("configured feature");
    expect(defined, "type", "minecraft:tree");
    const auto& config = object(defined, "config", 9);
    if (!member(config, "decorators", Kind::array).items().empty() ||
        !member(config, "force_dirt", Kind::boolean).as_bool() ||
        !member(config, "ignore_vines", Kind::boolean).as_bool())
        unsupported("decorators or site preparation");
    const auto& size = object(config, "minimum_size", 4);
    expect(size, "type", "minecraft:two_layers_feature_size");
    if (count(size, "limit") != 1 || count(size, "lower_size") || count(size, "upper_size") != 1)
        unsupported("minimum_size");
    const auto& trunk = object(config, "trunk_placer", 4);
    expect(trunk, "type", "minecraft:straight_trunk_placer");
    const auto& crown = object(config, "foliage_placer", 4);
    expect(crown, "type", "minecraft:fancy_foliage_placer");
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
            count(trunk, "height_rand_a"), count(trunk, "height_rand_b")};
}
} // namespace

std::expected<gameplay::FlatTree, std::string> read_flat_tree(const data::DataPacks& packs, std::string_view biome) {
    try {
        const auto definition = resource(packs, "worldgen/biome", biome);
        const auto& steps = member(definition, "features", Kind::array).items();
        // The only nonempty decoration step must be vegetal decoration.
        constexpr std::size_t vegetation = 9;
        if (steps.size() <= vegetation || steps.size() > 11) unsupported("decoration steps");
        for (std::size_t i = 0; i < steps.size(); ++i)
            if (steps[i].kind() != Kind::array || steps[i].items().size() != (i == vegetation ? 1u : 0u))
                unsupported("decoration stack");
        const auto& entry = steps[vegetation].items().front();
        if (entry.kind() != Kind::string) unsupported("placed feature reference");
        const auto placed = resource(packs, "worldgen/placed_feature", entry.as_string());
        const auto& placement = member(placed, "placement", Kind::array).items();
        if (placed.members().size() != 2 || placement.empty() || placement.size() > 2 ||
            placement.back().kind() != Kind::object || placement.back().members().size() != 2)
            unsupported("placement modifiers");
        if (placement.size() == 2) {
            if (placement.front().kind() != Kind::object || placement.front().members().size() != 1)
                unsupported("horizontal offset");
            expect(placement.front(), "type", "minecraft:in_square");
        }
        expect(placement.back(), "type", "minecraft:heightmap");
        expect(placement.back(), "heightmap", "WORLD_SURFACE_WG");
        const auto& name = member(placed, "feature", Kind::string).as_string();
        auto tree = read_feature(resource(packs, "worldgen/configured_feature", name));
        tree.in_square = placement.size() == 2;
        return tree;
    } catch (const std::invalid_argument& error) {
        return std::unexpected(error.what());
    }
}

} // namespace circuit::server
