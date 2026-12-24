// SPDX-License-Identifier: AGPL-3.0-only
#include "structure_treasure.hpp"
#include "structure_json.hpp"
#include <set>

namespace circuit::server::jigsaw {
using namespace structure_json;

namespace {
// Overlay by exact key first. An inactive or unselected definition
// still occupies its ordinal in the resolved decoration registry.
UndergroundOrder ordinals(const data::DataPacks& packs, std::string_view group, std::set<std::string> keys) {
    const auto* files = packs.resources("worldgen/structure");
    if (!files || files->size() > 8192) bad("absent or oversized structure step registry");
    std::size_t budget = 16u << 20;
    for (const auto& [name, bytes] : *files) {
        const auto body = load(files, name, budget);
        fields(body);
        const auto& step = text(field(body, "step"));
        if (step == group) keys.insert(name);
        else keys.erase(name);
    }
    std::vector<std::string> sorted(keys.begin(), keys.end());
    std::ranges::sort(sorted, {}, [](std::string_view key) {
        const auto colon = key.find(':');
        return std::pair{key.substr(colon + 1), key.substr(0, colon)};
    });
    UndergroundOrder result;
    for (unsigned i = 0; i < sorted.size(); ++i) result.emplace(sorted[i], i);
    return result;
}

} // namespace

// Registry keys in both 1.21.4 and 1.21.8 worldgen/structure folders.
UndergroundOrder underground_order(const data::DataPacks& packs) {
    return ordinals(packs, "underground_structures", {"minecraft:buried_treasure", "minecraft:mineshaft",
        "minecraft:mineshaft_mesa", "minecraft:trail_ruins", "minecraft:trial_chambers"});
}

UndergroundOrder deep_order(const data::DataPacks& packs) {
    return ordinals(packs, "underground_decoration", {"minecraft:ancient_city","minecraft:fortress",
                                                     "minecraft:nether_fossil"});
}

UndergroundOrder surface_order(const data::DataPacks& packs) {
    return ordinals(packs, "surface_structures", {"minecraft:bastion_remnant", "minecraft:desert_pyramid",
        "minecraft:end_city", "minecraft:igloo", "minecraft:jungle_pyramid", "minecraft:mansion",
        "minecraft:monument", "minecraft:ocean_ruin_cold", "minecraft:ocean_ruin_warm", "minecraft:pillager_outpost",
        "minecraft:ruined_portal", "minecraft:ruined_portal_desert", "minecraft:ruined_portal_jungle",
        "minecraft:ruined_portal_mountain", "minecraft:ruined_portal_nether", "minecraft:ruined_portal_ocean",
        "minecraft:ruined_portal_swamp", "minecraft:shipwreck", "minecraft:shipwreck_beached", "minecraft:stronghold",
        "minecraft:swamp_hut", "minecraft:village_desert", "minecraft:village_plains", "minecraft:village_savanna",
        "minecraft:village_snowy", "minecraft:village_taiga"});
}

Root treasure_settings(const StructureRegistry::Definition& definition, unsigned ordinal) {
    fields(definition.body, {"type", "step", "biomes", "spawn_overrides", "terrain_adaptation"});
    if (definition.step != "underground_structures" || definition.adaptation != "none" ||
        !field(definition.body, "spawn_overrides").members().empty())
        bad("unsupported buried treasure step, adaptation or spawns");
    auto pool = std::make_shared<Pool>();
    pool->entries.push_back({{}, {}, 1, false, true});
    pool->total = 1;
    Root result{};
    result.pool = std::move(pool);
    result.depth = 1;
    result.treasure = ordinal;
    return result;
}

std::optional<Assembly> treasure_marker(contracts::ChunkPos pos, const gameplay::StructureSet::Member& member,
    const Root& root, const Sites& sites, const StructureFloor& source) {
    auto origin = contracts::chunk_origin(pos, treasure_marker_y);
    origin.x += 9;
    origin.z += 9;
    if (!std::ranges::all_of(sites.palette(), [&](const auto& name) { return member.allows(name); })) {
        if (!sites.possible(member, origin.x, origin.z)) return {};
        const auto y = source(origin, StructureProbe::ocean_floor);
        if (!y || !member.allows(sites.biome(origin.x >> 2, *y >> 2, origin.z >> 2))) return {};
    }
    const gameplay::StructureBox box{origin, origin};
    return Assembly{{Piece{&root.pool->entries.front(), TemplateRotation::none, origin, box, {}}}, box, origin.y};
}
} // namespace circuit::server::jigsaw
