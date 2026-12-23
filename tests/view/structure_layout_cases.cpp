// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/structure_registry.hpp"
#include "../support/density_pack.hpp"
#include <array>
#include <bit>
#include <climits>

namespace {
using namespace circuit;
using test::require;
using contracts::ChunkPos;
using contracts::DimensionId;
using gameplay::StructureSet;
using gameplay::StructureLayout;
constexpr auto overworld = DimensionId::overworld;

StructureSet huts() {
    StructureSet value;
    value.name = "minecraft:swamp_huts";
    value.members.push_back({"minecraft:swamp_hut", 1, {"minecraft:swamp"}});
    value.spacing = 32;
    value.separation = 8;
    value.salt = 14357620;
    return value;
}

CIRCUIT_TEST("Structure placement retains signed regions and the two independent legacy seed steps") {
    // 1.21.4 and 1.21.8, fixed swamp, 128 flat layers, only swamp huts.
    // Locate from (3,7), (-1728,-1232), (1448,3096), then vary one region.
    const auto set = huts();
    constexpr auto seed = 726451ULL;
    const auto layout = StructureLayout::compile(seed, overworld, {set}, {}).value();
    for (const auto pos : {ChunkPos{13,3}, ChunkPos{-119,-96}, ChunkPos{67,213}}) {
        require(layout->selected(0, pos), "the observed hut is selected in its own signed region");
        require(!layout->selected(0, {pos.x + 1, pos.z}), "only one site per region");
    }
    require(set.candidate(seed - 341873128712ULL, {32,0}) == ChunkPos{45,3} &&
            set.candidate(seed - 132897987541ULL, {0,32}) == ChunkPos{13,35}, "the two shifted seeds");
    require(!set.candidate(seed, {INT_MIN, INT_MAX}), "outside the playable world");
}

CIRCUIT_TEST("Structure placement uses the legacy treasure, mineshaft and biased ring streams") {
    auto set = huts();
    set.name = "minecraft:buried_treasures";
    set.members = {{"minecraft:buried_treasure", 1, {"minecraft:beach"}}};
    set.spacing = 1;
    set.separation = 0;
    set.salt = 0;
    set.reduction = StructureSet::Frequency::treasure;
    set.frequency = .01f;
    set.locate_offset = {9,0,9};
    auto layout = StructureLayout::compile(726451, overworld, {set}, {}).value();
    for (const auto block : {contracts::BlockPos{265,0,89}, {665,0,89}, {201,0,601}, {-391,0,89}, {89,0,-423}}) {
        const auto pos = contracts::chunk_of(block);
        require(layout->selected(0, pos) && set.locate(pos) == block, "both versions locate the offset inside the chunk");
    }
    set.reduction = StructureSet::Frequency::mineshaft;
    set.frequency = .004f;
    set.name = "minecraft:mineshafts";
    set.locate_offset = {};
    set.members = {{"minecraft:mineshaft", 1, {"minecraft:plains"}}};
    StructureSet rings;
    rings.name = "minecraft:strongholds";
    rings.members = {{"minecraft:stronghold", 1, {"minecraft:plains"}}};
    rings.pattern = StructureSet::Pattern::concentric;
    rings.distance = 32;
    rings.spread = 3;
    rings.count = 128;
    rings.preferred = {"minecraft:plains"};
    const auto plains = [](int, int, int) -> std::string_view { return "minecraft:plains"; };
    layout = StructureLayout::compile(329731, overworld, {set, rings}, plains).value();
    require(layout->selected(0, {-12,3}), "the mineshaft located at (-192, 48)");
    require(layout->ring_positions(1).size() == 128 && layout->selected(1, {-19,-108}),
            "the stronghold located at (-304, -1728)");
}

CIRCUIT_TEST("Structure exclusions have finite work and preserve weighted alternatives") {
    auto primary = huts(), adjacent = huts();
    primary.exclude = adjacent.name;
    primary.name = "lab:primary";
    primary.exclusion_radius = 1;
    adjacent.active = false;
    auto layout = StructureLayout::compile(726451, overworld, {primary, adjacent}, {}).value();
    require(!layout->selected(0, {13,3}) && !layout->selected(1, {13,3}),
            "excluded dependencies can block starts without appearing as active sets");
    adjacent.exclude = primary.name;
    adjacent.exclusion_radius = 1;
    require(!StructureLayout::compile(1, overworld, {primary, adjacent}, {}), "cyclic exclusion");
    adjacent.exclude = "lab:third";
    primary.exclusion_radius = adjacent.exclusion_radius = 16;
    auto last = huts();
    last.name = "lab:third";
    require(!StructureLayout::compile(1, overworld, {primary, adjacent, last}, {}), "transitive scan budget");
    last.members.push_back({"lab:alternative", 5, {"minecraft:desert"}});
    layout = StructureLayout::compile(726451, overworld, {last}, {}).value();
    auto order = layout->attempts(0, {13,3});
    require(order.size() == 2 && order[0] != order[1] && layout->attempts(0, {13,3}) == order,
            "the same weighted order without replacement");
    last.members.front().weight = INT32_MAX;
    require(!StructureLayout::compile(1, overworld, {last}, {}), "weights cannot overflow a signed random bound");
}

CIRCUIT_TEST("Structure registry resolves source biomes, active dimensions, tag groups and flat overrides") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **contracts::BundleRegistry::select_for_simulation(id);
        test::DensityPack pack;
        pack.files["data/lab/tags/worldgen/biome/green.json"] = R"({"values":["minecraft:plains"]})";
        pack.files["data/lab/tags/worldgen/structure/ruins.json"] = R"({"values":["lab:house"]})";
        pack.files["data/lab/worldgen/structure/house.json"] = R"({
            "type":"minecraft:swamp_hut","biomes":"#lab:green","step":"surface_structures","spawn_overrides":{}})";
        constexpr auto file = "data/lab/worldgen/structure_set/houses.json";
        pack.files[file] = R"({"structures":[{"structure":"lab:house","weight":1}],"placement":{
            "type":"minecraft:random_spread","spread_type":"triangular","spacing":5,"separation":2,"salt":7}})";
        const data::RegistryLookup names = [](std::string_view type, std::string_view key) -> std::optional<bool> {
            if (type == "worldgen/biome") return key.empty() || key == "minecraft:plains";
            return {};
        };
        const auto load = [&] {
            pack.save();
            return data::DataPacks::load(bundle, {{}, {pack.root}}, names).value();
        };
        auto packs = load();
        const std::array<std::string, 1> plains{"minecraft:plains"}, end{"minecraft:the_end"}, absent{"lab:missing"};
        auto compiled = server::compile_structure_registry(packs, 90, overworld, plains, {}).value();
        require(compiled.definitions.contains("lab:house") && compiled.layout->sets().front().active &&
                compiled.layout->sets().front().members[0].allows("minecraft:plains"), "match a reported biome tag");
        auto site = compiled.layout->sets().front().candidate(90, {-1,-1}).value();
        require(site.x >= -5 && site.x <= -3 && site.z >= -5 && site.z <= -3, "triangular cell constraints");
        auto other = server::compile_structure_registry(packs, 90, DimensionId::the_end, end, {}).value();
        require(!other.layout->sets().front().active, "no matching End biome");
        const auto empty = std::span<const std::string>{};
        require(server::compile_structure_registry(packs, 90, overworld, plains, {}, empty)->layout->sets().empty(),
                "an empty list differs from an omitted one");
        require(!server::compile_structure_registry(packs, 90, overworld, plains, {}, absent), "missing selected set");
        pack.replace(file, R"("salt":7)", R"("salt":7,"salt":9)");
        packs = load();
        require(!server::compile_structure_registry(packs, 90, overworld, plains, {}), "duplicate placement parameter");
    }
}
} // namespace
