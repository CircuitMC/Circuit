// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/structure_registry.hpp"
#include "../support/density_pack.hpp"
#include <circuit/gameplay/structure_program.hpp>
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

// A source without a single start, which counts what a search asks for.
struct Barren final : gameplay::StructureProgram {
    StructureLayout::Handle plan;
    mutable std::size_t whole{}, wanted{}, others{};
    const StructureLayout& layout() const noexcept override { return *plan; }
    bool matches(const contracts::VersionBundle&, std::uint64_t, DimensionId) const noexcept override { return true; }
    std::expected<gameplay::StructureBirth, std::string> column(ChunkPos, const Existing&) const override { return {}; }
    std::expected<std::vector<std::string>, std::string> predict(ChunkPos) const override { ++whole; return {}; }
    std::expected<std::optional<std::string>, std::string> predict_member(
        ChunkPos, std::size_t set, const Wanted&) const override {
        ++(plan->sets()[set].name == "minecraft:swamp_huts" ? wanted : others);
        return std::nullopt;
    }
};

CIRCUIT_TEST("a map search asks for the starts of its own sets and gives up after a bounded number of sites") {
    auto other = huts();
    other.name = "minecraft:igloos";
    other.members.front().name = "minecraft:igloo";
    other.salt = 14357618;
    Barren source;
    source.plan = StructureLayout::compile(726451, overworld, {other, huts()}, {}).value();
    const std::vector<std::string> names{"minecraft:swamp_hut"};
    const auto unknown = [](ChunkPos) { return nullptr; };
    require(!source.map_target({8, 64, 8}, names, false, unknown), "nothing to find");
    require(source.whole == 0 && source.others == 0, "a map asks only for the sets of its structures");
    require(source.wanted == 101 * 101, "every region within fifty of an ordinary map");
    source.wanted = 0;
    require(!source.map_target({8, 64, 8}, names, true, unknown), "nothing new to find");
    require(source.wanted == 201 * 201, "every region within a hundred of a map to a new place");
    source.wanted = 0;
    require(!source.map_target({8, 64, 8}, std::vector<std::string>{names[0], "minecraft:igloo"}, true, unknown), "nor of two sets");
    require(source.wanted + source.others == gameplay::StructureProgram::map_sites, "the sites of one map are bounded");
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
    layout = StructureLayout::compile(329731, overworld, {set, rings}, plains, {.seed = 0, .fixed_biome = true}).value();
    require(layout->selected(0, {-12,3}), "the mineshaft located at (-192, 48)");
    require(layout->ring_positions(1).size() == 128 && layout->selected(1, {-19,-108}),
            "the stronghold located at (-304, -1728)");
    // Both releases, /locate from the first four rings. A flat world gives the
    // same answers for the seeds 0 and 329731. A single biome world does not.
    const auto sites = [&](std::uint64_t seed, std::optional<std::uint64_t> fixed) {
        return StructureLayout::compile(seed, overworld, {rings}, plains, {.seed = fixed, .fixed_biome = true}).value();
    };
    const auto flat = sites(329731, 0), five = sites(5, {}), mixed = sites(329731, {});
    constexpr std::array<ChunkPos, 34> flat_sites{{
        {-694,273}, {-688,-22}, {-641,-307}, {-512,521}, {-498,-25}, {-433,-528}, {-422,-339}, {-395,262},
        {-297,-93}, {-242,654}, {-210,190}, {-181,-642}, {-164,455}, {-133,-489}, {-95,73}, {-81,-342},
        {-19,-108}, {48,713}, {70,312}, {96,-717}, {127,49}, {143,511}, {186,-493}, {218,-206}, {282,93},
        {349,653}, {361,-584}, {375,297}, {449,-295}, {539,22}, {584,456}, {614,-407}, {679,-128}, {706,181}}};
    constexpr std::array<ChunkPos, 34> five_sites{{
        {-696,-28}, {-663,-322}, {-639,262}, {-504,533}, {-480,-13}, {-431,-507}, {-424,309}, {-399,-288},
        {-295,19}, {-238,647}, {-207,-722}, {-187,-287}, {-158,453}, {-155,-506}, {-138,273}, {-116,84},
        {-16,-98}, {52,668}, {99,-668}, {119,51}, {148,483}, {157,-316}, {168,-513}, {187,289}, {318,-23},
        {319,580}, {380,-607}, {415,315}, {423,-299}, {481,8}, {582,452}, {607,-411}, {655,-114}, {713,172}}};
    constexpr std::array<ChunkPos, 34> mixed_sites{{
        {-708,67}, {-689,-237}, {-628,355}, {-530,-483}, {-503,-52}, {-423,245}, {-403,538}, {-365,-316},
        {-305,124}, {-275,-222}, {-271,-621}, {-222,506}, {-162,699}, {-121,-522}, {-63,-77}, {-44,347},
        {-39,131}, {5,-703}, {46,-301}, {99,465}, {137,709}, {153,-31}, {201,-457}, {271,213}, {282,-110},
        {297,-635}, {371,322}, {400,-245}, {423,596}, {518,-442}, {533,53}, {626,367}, {687,-214}, {722,80}}};
    for (std::size_t i = 0; i < flat_sites.size(); ++i)
        require(flat->selected(0, flat_sites[i]) && five->selected(0, five_sites[i]) &&
                mixed->selected(0, mixed_sites[i]), "located stronghold " + std::to_string(i));
}
CIRCUIT_TEST("a layout searches only the stronghold rings that a question needs") {
    StructureSet rings;
    rings.name = "minecraft:strongholds";
    rings.members = {{"minecraft:stronghold", 1, {"minecraft:plains"}}};
    rings.pattern = StructureSet::Pattern::concentric;
    rings.distance = 32;
    rings.spread = 3;
    rings.count = 128;
    rings.preferred = {"minecraft:plains"};
    int asked = 0;
    // One search reads a square of 57 by 57 quarts.
    constexpr int search = 57 * 57;
    const auto patches = [&](int x, int, int z) -> std::string_view {
        ++asked;
        return ((x >> 5) + (z >> 5)) & 1 ? "minecraft:plains" : "minecraft:ocean";
    };
    const auto compile = [&] { return StructureLayout::compile(5, overworld, {rings}, patches).value(); };
    const auto all = compile()->ring_positions(0);
    require(all.size() == 128 && asked == 128 * search, "every ring");
    asked = 0;
    const auto layout = compile();
    require(asked == 0 && !layout->selected(0, {}) && asked == 0, "no search at the origin");
    for (const auto site : all) {
        const int before = asked;
        require(layout->selected(0, site) && asked - before <= 2 * search, "a site by its own column");
        require(!layout->selected(0, {site.x + 1, site.z}) || std::ranges::contains(all, ChunkPos{site.x + 1, site.z}),
                "no other column");
    }
    require(asked == 128 * search, "each ring once");
    for (const contracts::BlockPos at : {contracts::BlockPos{0, 0, 0}, {-4000, 90, 2500}, {19000, 0, -21000}}) {
        const auto far = [&](ChunkPos pos) {
            const auto x = std::int64_t{pos.x} * 16 - at.x, z = std::int64_t{pos.z} * 16 - at.z;
            return x * x + z * z;
        };
        auto expected = all;
        std::ranges::stable_sort(expected, {}, far);
        const auto fresh = compile();
        asked = 0;
        std::vector<ChunkPos> seen;
        fresh->nearest_rings(0, at, [&](ChunkPos pos) { seen.push_back(pos); return true; });
        require(seen.size() == 1 && seen.front() == expected.front() && asked <= 4 * search, "the nearest after few searches");
        seen.clear();
        fresh->nearest_rings(0, at, [&](ChunkPos pos) { seen.push_back(pos); return false; });
        require(seen == expected, "all of them in order");
    }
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
