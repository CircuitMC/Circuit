// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/density_preset.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/world_generator.hpp"
#include "../support/density_pack.hpp"
#include "survival_day.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/structure_program.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>

namespace circuit::test {
namespace {
using namespace contracts;
namespace registry = gameplay::registry;

// Nine by nine cells around the trunk of a swamp tree, x fastest, in layers
// from the root upwards, as the official server of each version left them in
// the world of the seed below (L leaves, O log, v vine, ? a ground plant).
struct Grown {
    BlockPos root;
    std::array<std::string_view, 6> layers;
};
constexpr Grown newer{{841, 66, 728}, {
    ".v...v...v.......vv............?.?....?.O...vv.?..................?......vv.v.v..",
    ".v...v...v.......vv.....................O...vv...........................vv.v.v..",
    ".v...v...vLLLLLLLvvLLLLLLL..LLLLLLL..LLLOLLLvvLLLLLLL..LLLLLLL..LLLLLLL..vv.v.v..",
    ".....v...vLLLLLL..vLLLLLLL..LLLLLLL..LLLOLLL.vLLLLLLL..LLLLLLL..LLLLLLv...v.v.v..",
    "............vvv......LLL....vLLLLL....LLOLLv..vLLLLL....LLLLv.....v..............",
    "............v.v......LLL....vLLLLL....LLLLLv..vLLLLL.....LLLv...................."}};
constexpr Grown earlier{{779, 68, 619}, {
    ".vv.vvvv.........v....?......?.....?....O...?.......??..?....??.v.....??.vv.?vv??",
    ".vv.vvvv.........v.................v....O............v..........v........vv..vv..",
    ".vv.vvvv..LLLLLLLv.LLLLLLL..LLLLLLLv.LLLOLLL..LLLLLLLv.LLLLLLL..vLLLLLL..vv..vv..",
    ".vv..v....LLLLLLL..LLLLLLL..LLLLLLLv.LLLOLLL..LLLLLLL..LLLLLLL..LLLLLL...v...vv..",
    "....................LLLLv...vLLLLL....LLOLL...vLLLLLv...LLLLL....vv..v...........",
    "....................vLLL....vLLLLL....LLLLL...vLLLLLv....LLL......v.............."}};

// Seven by seven cells around the large dripstone at x 746, z 916 from y 7
// upwards, the same in both releases (D dripstone block, # cave wall).
constexpr BlockPos cavern{746, 7, 916};
constexpr std::array<std::string_view, 12> dripstone{
    "................D.....DDD.....D##################", "................D......DD.....DDD...............#",
    ".......................DD......D.................", ".................D.....DDD.....D.................",
    "........................D........................", "........................D........................",
    ".................................................", "........................D........................",
    ".......................DDD.....D.................", ".................D.....DDD.....D.................",
    "................DDD....DDD....DD.................", "######.###......DDD....DDD....DDD................"};

// Every dripstone block (D) and pointed dripstone (p) of the column at (45, 47),
// one hexadecimal x and z each. One cluster made nearly all of them, the same
// in both releases.
struct Layer { int y; char kind; std::string_view cells; };
constexpr ChunkPos cluster{45, 47};
constexpr std::array<Layer, 21> clustered{{
    {-10, 'D', "00"}, {-6, 'D', "d1"}, {-5, 'D', "d1 c2"}, {-4, 'D', "d1 c2 d2 d3"}, {-3, 'D', "d1 c2 d2 d3"},
    {-2, 'D', "f1 d2 d3 e3"}, {-1, 'D', "f1 e2 d3 e3"}, {-1, 'p', "d2"}, {0, 'D', "f1 e2 e3"}, {0, 'p', "e1"},
    {1, 'p', "e1 f1 e3"}, {2, 'D', "d1"}, {2, 'p', "e1 e3"}, {3, 'D', "d1 e1"}, {3, 'p', "e3"},
    {4, 'D', "e1 f1 e2"}, {4, 'p', "e3"}, {5, 'D', "f1 e2 e3 09"}, {6, 'D', "f1 e2 e3 09 0a"}, {7, 'D', "e3"},
    {13, 'D', "2f 3f"}}};

// The ores of the Nether column at (38, 33) in the same form: quartz (q) and
// ancient debris (a). Their height ranges end below the generated 128 blocks,
// not below the build height.
constexpr ChunkPos veins{38, 33};
constexpr std::array<Layer, 6> ores{{
    {9, 'q', "0a 1a"}, {10, 'q', "1a"}, {13, 'a', "6d"}, {13, 'q', "15 25"},
    {14, 'q', "30 40 50 60 31 41 51 61 14 15 25 35 26 36 46 37 47"}, {15, 'q', "30 40 50 60 31 41 51 61 36 46 47"}}};

// The village that the official server started in the column (5, 6) of each
// preset: its kind, the number of its pieces and the box of the first one.
// The default preset was recorded in both releases, the others in 1.21.8.
struct Village { std::string_view preset, name; std::size_t pieces; BlockPos low, high; };
constexpr std::array<Village, 3> villages{{
    {"minecraft:normal", "minecraft:village_taiga", 93, {63, 71, 96}, {80, 73, 117}},
    {"minecraft:large_biomes", "minecraft:village_plains", 151, {71, 76, 96}, {80, 82, 105}},
    {"minecraft:amplified", "minecraft:village_taiga", 119, {63, 135, 96}, {80, 137, 117}}}};

// Every cell of the named blocks below y 128 in one column, layer by layer.
void same_layers(const gameplay::Terrain& field, ChunkPos at, int bottom, const std::map<std::string_view, char>& kinds,
                 std::span<const Layer> expected, const std::string& what) {
    const auto cells = field.column(at);
    const auto palette = field.palette();
    std::map<std::pair<int, char>, std::string> found;
    for (std::size_t i = 0; i < cells.size() && bottom + static_cast<int>(i / 256) < 128; ++i) {
        const auto state = gameplay::physics::registry_state_of(palette[cells[i]]);
        const auto kind = kinds.find(registry::game_name(*registry::block_of(state.value())));
        if (kind == kinds.end()) continue;
        auto& layer = found[{bottom + static_cast<int>(i / 256), kind->second}];
        if (!layer.empty()) layer += ' ';
        layer += "0123456789abcdef"[i % 16];
        layer += "0123456789abcdef"[i / 16 % 16];
    }
    require(found.size() == expected.size(), what + ": number of layers");
    for (const auto& layer : expected)
        require((found[{layer.y, layer.kind}]) == layer.cells, what + ": layer " + std::to_string(layer.y));
}

// /place jigsaw minecraft:ancient_city/city_center minecraft:city_anchor 7 8 200 8
// in the official 1.21.8 world of this seed, twice with the same layout. Only
// the sculk differs between the two, and with it the blocks that it replaces.
gameplay::GenerationWindow open_air() {
    return {[](ChunkPos) { return true; }, [](BlockPos) { return gameplay::blocks::air(); },
            [](BlockPos) { return std::string_view("minecraft:plains"); }, 0};
}
gameplay::GeneratedPlacement city(const VersionBundle& bundle, const data::DataPacks& packs, const gameplay::Terrain::Handle& world) {
    const auto service = server::world_generator(bundle, packs, world, 20261223);
    gameplay::LevelRandom random(1);
    const auto placed = service->jigsaw(DimensionId::overworld,
        {"minecraft:ancient_city/city_center", "minecraft:city_anchor", 7, {8, 200, 8}}, open_air(), random);
    require(placed.has_value(), placed ? "" : placed.error().message);
    return *placed;
}
void placed_city(const VersionBundle& bundle, const data::DataPacks& packs, const gameplay::Terrain::Handle& world) {
    const auto placed = city(bundle, packs, world);
    BlockPos low{INT32_MAX, INT32_MAX, INT32_MAX}, high{INT32_MIN, INT32_MIN, INT32_MIN};
    std::map<std::string_view, int> count;
    int seam = 0;
    for (const auto& [p, state, object] : placed.blocks) {
        const auto name = registry::game_name(*registry::block_of(gameplay::physics::registry_state_of(state).value()));
        if (name == "air" || name == "cave_air") continue;
        ++count[name];
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
        // The floor of the barracks that cross from one column into the next.
        if (p.x == 31 && p.y == 177 && p.z >= -60 && p.z <= -51) ++seam;
    }
    require(low == BlockPos{-103, 175, -116} && high == BlockPos{132, 205, 132}, "the extent of the placed city");
    for (const auto& [name, expected] : std::initializer_list<std::pair<std::string_view, int>>{
             {"gray_wool", 8323}, {"deepslate_tile_stairs", 2305}, {"chiseled_deepslate", 1301}, {"deepslate_brick_stairs", 535},
             {"polished_basalt", 274}, {"dark_oak_planks", 226}, {"soul_lantern", 145}, {"white_candle", 126}, {"packed_ice", 124},
             {"reinforced_deepslate", 56}, {"redstone_wire", 45}, {"chest", 30}, {"redstone_lamp", 23}, {"comparator", 9}})
        require(count[name] == expected, "the placed city: " + std::string(name) + " " + std::to_string(count[name]));
    require(seam == 10, "sculk of the next column leaves the floor in place");
}

// What an explorer map finds. The search before the biome bound surveyed every
// site and gave the same answers, after 11, 54, 13 and 75 seconds of a -O1 build.
void charted(const gameplay::StructureProgram& structures) {
    struct Chart { std::string name; BlockPos from; ChunkPos to; };
    for (const auto& [name, from, to] : {Chart{"minecraft:mansion", {-70000, 64, 0}, {-4067, 350}},
             Chart{"minecraft:swamp_hut", {-40000, 64, 17000}, {-2871, 816}},
             Chart{"minecraft:jungle_pyramid", {80000, 64, 85000}, {4873, 5485}},
             Chart{"minecraft:village_snowy", {-70000, 64, 0}, {-4225, 221}}}) {
        const std::vector<std::string> names{name};
        const auto found = structures.map_target(from, names, true, [](ChunkPos) { return nullptr; });
        require(found && found->origin == to && found->structure == name, "the map to a " + name);
    }
}

// Fossils in columns that the bounds of a neighbour's ruined portal reach.
void shared_columns(const gameplay::Terrain& nether, int expected) {
    const auto palette = nether.palette();
    {
        const ChunkPos pos{-308, 442};
        const auto cells = nether.column(pos);
        const auto bones = std::ranges::count_if(cells, [&](auto cell) {
            const auto state = gameplay::physics::registry_state_of(palette[cell]);
            return state && registry::game_name(*registry::block_of(*state)) == "bone_block";
        });
        require(bones == expected, "the fossil in column " + std::to_string(pos.x) + " " + std::to_string(pos.z));
    }
}

// A command starts a village in any biome. Generation has asked for the same
// site before and does so again, and the two must not see each other's answer.
void placed_village(const VersionBundle& bundle, const data::DataPacks& packs, const gameplay::Terrain::Handle& world) {
    const std::string village = "minecraft:village_plains";
    const auto& structures = *world->structures();
    const auto sets = structures.layout().sets();
    const auto set = std::ranges::find(sets, "minecraft:villages", &gameplay::StructureSet::name);
    require(set != sets.end(), "the villages");
    const auto any = [](std::string_view) { return true; };
    const auto service = server::world_generator(bundle, packs, world, 20261223);
    gameplay::LevelRandom random(1);
    for (int region = 1; region < 100; ++region) {
        const auto site = set->candidate(structures.layout().seed(), {region * set->spacing, 0});
        const auto index = static_cast<std::size_t>(set - sets.begin());
        if (!site || structures.predict_member(*site, index, any).value()) continue;
        const auto placed = service->structure(DimensionId::overworld, village, {site->x * 16 + 8, 64, site->z * 16 + 8},
                                               open_air(), random);
        require(placed.has_value(), placed ? "" : "a command after generation refused the site: " + placed.error().message);
        const auto natural = structures.initial(*site);
        require(!structures.predict_member(*site, index, any).value() &&
                (!natural || !natural->structures().start(village)), "the placed village stays out of generation");
        return;
    }
    require(false, "a site without a village");
}

// The presets of the official jar with every feature and structure of their
// data packs, none left out. The seed is one of the recorded official worlds.
struct Stock {
    const VersionBundle& bundle;
    data::DataPacks packs;
    gameplay::Terrain::Handle world;
};
std::optional<Stock> load_stock(std::string_view preset, bool older,
                                server::GeneratorRevision revision = server::GeneratorRevision::latest) {
    const auto& bundle = **BundleRegistry::select_for_replay(older ? "java-1.21.4" : "java-1.21.8", portal_rules);
    const auto* jar = official_jar(older ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    const char* reports = official_reports(older ? "CIRCUIT_BIOME_REPORTS_1_21_4" : "CIRCUIT_BIOME_REPORTS_1_21_8");
    if (!jar || !reports) return {};
    auto data = server::load_server_data(bundle, {jar, {}, reports});
    require(data.has_value(), data ? "" : data.error());
    const auto world = server::read_spatial_preset(bundle, *data->packs, std::string(preset), 20261223, true,
                                                   gameplay::ClimateTies::column, true, revision);
    require(world.has_value(), world ? "" : std::string(preset) + " of " + std::string(bundle.id) + ": " + world.error());
    return Stock{bundle, std::move(*data->packs), *world};
}

void stock(std::string_view preset, bool older) {
    const auto loaded = load_stock(preset, older);
    if (!loaded) return;
    const auto& [bundle, packs, world] = *loaded;
    const std::map<DimensionId, std::string_view> ground{{DimensionId::overworld, "deepslate"},
        {DimensionId::the_nether, "netherrack"}, {DimensionId::the_end, "end_stone"}};
    for (const auto& [level, expected] : ground) {
        const auto* field = world->select(level);
        require(field && field->biomes() && field->structures(), "each dimension has biomes and structures");
        const auto cells = field->column({0, 0});
        const auto palette = field->palette();
        require(std::ranges::any_of(cells, [&](auto cell) {
            const auto state = gameplay::physics::registry_state_of(palette[cell]);
            return state && registry::game_name(*registry::block_of(*state)) == expected;
        }), "the ground of dimension " + std::to_string(static_cast<int>(level)));
    }
    const auto& village = *std::ranges::find(villages, preset, &Village::preset);
    const auto origin = world->select(DimensionId::overworld)->structures()->initial({5, 6});
    require(origin.has_value(), origin ? "" : std::string(preset) + " leaves out the recorded village: " + origin.error());
    const auto* start = origin->structures().start(village.name);
    require(start && start->pieces.size() == village.pieces && start->pieces.front().box.low == village.low &&
            start->pieces.front().box.high == village.high, "the recorded village of " + std::string(preset));
}

// What the official servers made of this seed, block by block.
void recorded(bool older) {
    const auto loaded = load_stock("minecraft:normal", older);
    if (!loaded) return;
    const auto& [bundle, packs, world] = *loaded;
    const auto& [root, layers] = older ? earlier : newer;
    const auto* field = world->select(DimensionId::overworld);
    const auto palette = field->palette();
    const auto name = [&](const gameplay::Terrain::Cells& cells, int x, int y, int z) {
        const auto at = (y - bundle.world.min_y) * 256 + (z & 15) * 16 + (x & 15);
        return registry::game_name(*registry::block_of(
            gameplay::physics::registry_state_of(palette[cells[static_cast<std::size_t>(at)]]).value()));
    };
    const auto cave = field->column(chunk_of(cavern));
    for (int y = 0; y < static_cast<int>(dripstone.size()); ++y)
        for (int i = 0; i < 49; ++i) {
            const char expected = dripstone[static_cast<std::size_t>(y)][static_cast<std::size_t>(i)];
            const auto block = name(cave, cavern.x - 3 + i % 7, cavern.y + y, cavern.z - 3 + i / 7);
            require(expected == '#' || (block == "dripstone_block") == (expected == 'D'),
                    "the recorded large dripstone, layer " + std::to_string(y) + " cell " + std::to_string(i));
        }
    same_layers(*field, cluster, bundle.world.min_y, {{"dripstone_block", 'D'}, {"pointed_dripstone", 'p'}}, clustered,
                "the recorded cluster");
    same_layers(*world->select(DimensionId::the_nether), veins, 0,
                {{"nether_quartz_ore", 'q'}, {"ancient_debris", 'a'}, {"nether_gold_ore", 'g'}}, ores, "the recorded ores");

    // Gravel from one column over tuff from its neighbour, whichever is decorated first.
    for (const BlockPos p : {BlockPos{743, -24, 925}, BlockPos{742, -23, 923}, BlockPos{741, -23, 924}, BlockPos{743, -23, 925}})
        require(name(cave, p.x, p.y, p.z) == "gravel", "tuff does not replace a neighbour's gravel");

    const auto cells = field->column(chunk_of(root));
    const std::map<std::string_view, char> marks{{"air", '.'}, {"oak_log", 'O'}, {"oak_leaves", 'L'}, {"vine", 'v'}};
    for (int y = 0; y < static_cast<int>(layers.size()); ++y) {
        std::string layer;
        for (int z = -4; z <= 4; ++z) for (int x = -4; x <= 4; ++x) {
            const auto mark = marks.find(name(cells, root.x + x, root.y + y, root.z + z));
            layer += mark == marks.end() ? '?' : mark->second;
        }
        require(layer == layers[static_cast<std::size_t>(y)],
                "the recorded swamp tree of " + std::string(bundle.id) + ", layer " + std::to_string(y) + ": " + layer);
    }
}

// The default preset with and without a pack that takes the large dripstone out.
void without_dripstone(const std::function<void(const VersionBundle&, const gameplay::Terrain&, const gameplay::Terrain&)>& compare) {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    const auto* jar = official_jar("CIRCUIT_VANILLA_JAR_1_21_8");
    const char* reports = official_reports("CIRCUIT_BIOME_REPORTS_1_21_8");
    if (!jar || !reports) return;
    DensityPack pack;
    pack.files.clear();
    pack.files["pack.mcmeta"] = R"({"pack":{"pack_format":81,"description":"No large dripstone"}})";
    pack.files["data/minecraft/worldgen/configured_feature/large_dripstone.json"] = R"({"type":"minecraft:no_op","config":{}})";
    pack.save();
    const auto load = [&](std::vector<std::filesystem::path> extra) {
        const auto data = server::load_server_data(bundle, {jar, std::move(extra), reports});
        require(data.has_value(), data ? "" : data.error());
        const auto world = server::read_spatial_preset(bundle, *data->packs, "minecraft:normal", 20261223, true,
                                                       gameplay::ClimateTies::column, true, server::GeneratorRevision::latest);
        require(world.has_value(), world ? "" : world.error());
        return *world;
    };
    compare(bundle, *load({}), *load({pack.root}));
}
CIRCUIT_TEST("an external pack changes one feature of the default preset") {
    without_dripstone([](const VersionBundle& bundle, const gameplay::Terrain& plain, const gameplay::Terrain& changed) {
        const auto stone = [&](const gameplay::Terrain& world, BlockPos p) {
            const auto cells = world.column(chunk_of(p));
            const auto cell = cells[static_cast<std::size_t>((p.y - bundle.world.min_y) * 256 + (p.z & 15) * 16 + (p.x & 15))];
            return registry::game_name(*registry::block_of(gameplay::physics::registry_state_of(world.palette()[cell]).value())) ==
                   "dripstone_block";
        };
        const BlockPos middle{746, 8, 916};
        require(stone(plain, middle) && !stone(changed, middle), "the pack's feature replaces the built-in one");
    });
}
CIRCUIT_TEST("an external pack leaves the columns without its feature as they are") {
    without_dripstone([](const VersionBundle&, const gameplay::Terrain& plain, const gameplay::Terrain& changed) {
        const auto before = plain.column({0, 0}), after = changed.column({0, 0});
        for (std::size_t i = 0; i < before.size(); ++i)
            require(plain.palette()[before[i]] == changed.palette()[after[i]], "a column without the feature stays");
    });
}
CIRCUIT_TEST("the default preset of 1.21.4 places the recorded features") { recorded(true); }
CIRCUIT_TEST("the default preset of 1.21.8 places the recorded features") { recorded(false); }
// A world keeps the output of its revision: this one belongs to revision 1.
CIRCUIT_TEST("the default preset of 1.21.8 keeps the city and the lost fossil of generator revision 1") {
    const auto loaded = load_stock("minecraft:normal", false, server::GeneratorRevision::official);
    if (!loaded) return;
    shared_columns(*loaded->world->select(DimensionId::the_nether), 0);
    const auto placed = city(loaded->bundle, loaded->packs, loaded->world);
    std::uint64_t digest = 14695981039346656037u;
    const auto mix = [&](std::uint32_t value) { digest = (digest ^ value) * 1099511628211u; };
    int seam = 0;
    for (const auto& [p, state, object] : placed.blocks) {
        for (const int n : {p.x, p.y, p.z}) mix(static_cast<std::uint32_t>(n));
        mix(gameplay::physics::registry_state_of(state).value());
        seam += p.x == 31 && p.y == 177 && p.z >= -60 && p.z <= -51 && !state.is_air();
    }
    require(placed.blocks.size() == 56405 && seam == 1 && digest == 9946129430660013939u, "the city of revision 1: " +
            std::to_string(placed.blocks.size()) + " blocks, " + std::to_string(seam) + " of the floor, " + std::to_string(digest));
}
CIRCUIT_TEST("the default preset of 1.21.8 places a city, keeps shared columns and finds what maps lead to") {
    const auto loaded = load_stock("minecraft:normal", false);
    if (!loaded) return;
    charted(*loaded->world->structures());
    shared_columns(*loaded->world->select(DimensionId::the_nether), 21);
    placed_village(loaded->bundle, loaded->packs, loaded->world);
    placed_city(loaded->bundle, loaded->packs, loaded->world);
}
CIRCUIT_TEST("the default preset of 1.21.4 loads with its features and structures") {
    stock("minecraft:normal", true);
}
CIRCUIT_TEST("the default preset of 1.21.8 loads with its features and structures") {
    stock("minecraft:normal", false);
}
CIRCUIT_TEST("the large biomes preset of 1.21.4 loads with its features and structures") {
    stock("minecraft:large_biomes", true);
}
CIRCUIT_TEST("the large biomes preset of 1.21.8 loads with its features and structures") {
    stock("minecraft:large_biomes", false);
}
CIRCUIT_TEST("the amplified preset of 1.21.4 loads with its features and structures") {
    stock("minecraft:amplified", true);
}
CIRCUIT_TEST("the amplified preset of 1.21.8 loads with its features and structures") {
    stock("minecraft:amplified", false);
}

void first_day(bool older) {
    const auto* version = older ? "java-1.21.4" : "java-1.21.8";
    const auto* jar = live::jar_of(version);
    const auto* reports = official_reports(older ? "CIRCUIT_BIOME_REPORTS_1_21_4" : "CIRCUIT_BIOME_REPORTS_1_21_8");
    if (!jar || !reports) return;
    live::FirstDay day(version, jar, reports, older ? earlier.root : newer.root);
    day.harvest();
    day.workshop();
    day.meal();
    day.night();
    day.reopen();
}

CIRCUIT_TEST("first survival day through the server loop (1.21.4)") { first_day(true); }
CIRCUIT_TEST("first survival day through the server loop (1.21.8)") { first_day(false); }
} // namespace
} // namespace circuit::test
