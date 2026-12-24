// SPDX-License-Identifier: AGPL-3.0-only
#include "biome_population.hpp"
#include "density_json.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <limits>
#include <string_view>

namespace circuit::server {
namespace {
using namespace density_json;
using Population = gameplay::BiomePopulation;
using Category = Population::Category;
using EntityKind = gameplay::EntityKind;

std::size_t category(std::string_view key) {
    constexpr std::array<std::string_view, static_cast<std::size_t>(Category::count)> keys{
        "monster", "creature", "ambient", "axolotls", "underground_water_creature", "water_creature",
        "water_ambient", "misc"};
    const auto it = std::ranges::find(keys, key);
    if (it == keys.end()) unsupported("population category");
    return it - keys.begin();
}

std::optional<EntityKind> kind(const protocol::ContentTables& tables, const std::string& name) {
    if (!name.starts_with("minecraft:") || !tables.entity_type(name)) unsupported("spawner entity type");
    for (int id = 1; id < gameplay::entity_kind_count; ++id) {
        auto type = static_cast<EntityKind>(id);
        if (const auto* row = gameplay::entity_descriptor(type); row && row->wire_type == name) return type;
    }
    return {};
}
} // namespace

gameplay::BiomePopulation read_population(const contracts::VersionBundle& bundle, const auth::Json& biome) {
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    if (!tables) unsupported("biome population registry");
    Population result;
    if (biome.find("creature_spawn_probability")) {
        result.generation_chance = static_cast<float>(number(biome, "creature_spawn_probability", 0., 1.));
        if (result.generation_chance > .9999999f) unsupported("creature spawn probability");
    }
    const auto& pools = field(biome, "spawners");
    if (pools.kind() != Kind::object || pools.members().size() > result.pools.size())
        unsupported("population categories");
    for (const auto& [key, list] : pools.members()) {
        auto& pool = result.pools[category(key)];
        field(pools, key);
        if (list.kind() != Kind::array || list.items().size() > 256) unsupported("biome spawn list");
        for (const auto& entry : list.items()) {
            if (entry.kind() != Kind::object || entry.members().size() != 4) unsupported("biome spawn group");
            const auto& name = text(entry, "type");
            const auto weight = integer(entry, "weight", 1, std::numeric_limits<int>::max() - pool.total);
            const auto first = integer(entry, "minCount", 1, 256);
            const auto last = integer(entry, "maxCount", first, 256);
            pool.groups.push_back({name, kind(*tables, name), weight, first, last});
            pool.total += weight;
        }
    }
    const auto& prices = field(biome, "spawn_costs");
    if (prices.kind() != Kind::object || prices.members().size() > 256) unsupported("biome spawn costs");
    for (const auto& [name, cost] : prices.members()) {
        object(prices, name, 2);
        result.costs.push_back({name, kind(*tables, name), number(cost, "charge", 0., 1e12),
                                number(cost, "energy_budget", 0., 1e12)});
    }
    return result;
}

} // namespace circuit::server
