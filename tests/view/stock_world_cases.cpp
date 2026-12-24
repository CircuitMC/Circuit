// SPDX-License-Identifier: AGPL-3.0-only
#include "../../src/server/density_preset.hpp"
#include "../../src/server/server_data.hpp"
#include "../support/density_pack.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/structure_program.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <map>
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

// The presets of the official jar with every feature and structure of their
// data packs, none left out. The seed is one of the recorded official worlds.
void stock(std::string_view preset) {
    for (const bool older : {true, false}) {
        const auto& bundle = **BundleRegistry::select_for_replay(older ? "java-1.21.4" : "java-1.21.8", portal_rules);
        const auto* jar = official_jar(older ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        const auto* variable = older ? "CIRCUIT_BIOME_REPORTS_1_21_4" : "CIRCUIT_BIOME_REPORTS_1_21_8";
        const char* reports = std::getenv(variable);
        if (jar && (!reports || !*reports)) {
            detail::jar_missing().store(true);
            std::cerr << "NOT RUN " << preset << " of " << bundle.id << ": " << variable << " is not set\n";
        }
        if (!jar || !reports || !*reports) continue;
        const auto data = server::load_server_data(bundle, {jar, {}, reports});
        require(data.has_value(), data ? "" : data.error());
        const auto world = server::read_spatial_preset(bundle, *data->packs, std::string(preset), 20261223, true,
                                                       gameplay::ClimateTies::column, true);
        require(world.has_value(), world ? "" : std::string(preset) + " of " + std::string(bundle.id) + ": " + world.error());
        const std::map<DimensionId, std::string_view> ground{{DimensionId::overworld, "deepslate"},
            {DimensionId::the_nether, "netherrack"}, {DimensionId::the_end, "end_stone"}};
        for (const auto& [level, expected] : ground) {
            const auto* field = (*world)->select(level);
            require(field && field->biomes() && field->structures(), "each dimension has biomes and structures");
            const auto cells = field->column({0, 0});
            const auto palette = field->palette();
            require(std::ranges::any_of(cells, [&](auto cell) {
                const auto state = gameplay::physics::registry_state_of(palette[cell]);
                return state && registry::game_name(*registry::block_of(*state)) == expected;
            }), "the ground of dimension " + std::to_string(static_cast<int>(level)));
        }
        const auto& village = *std::ranges::find(villages, preset, &Village::preset);
        const auto origin = (*world)->select(DimensionId::overworld)->structures()->initial({5, 6});
        require(origin.has_value(), origin ? "" : std::string(preset) + " leaves out the recorded village: " + origin.error());
        const auto* start = origin->structures().start(village.name);
        require(start && start->pieces.size() == village.pieces && start->pieces.front().box.low == village.low &&
                start->pieces.front().box.high == village.high, "the recorded village of " + std::string(preset));
        if (preset != "minecraft:normal") continue;
        const auto& [root, layers] = older ? earlier : newer;
        const auto* field = (*world)->select(DimensionId::overworld);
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
        same_layers(*(*world)->select(DimensionId::the_nether), veins, 0,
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
}

CIRCUIT_TEST("an external pack changes one feature of the default preset and leaves the rest") {
    const auto& bundle = **BundleRegistry::select_for_replay("java-1.21.8", portal_rules);
    const auto* jar = official_jar("CIRCUIT_VANILLA_JAR_1_21_8");
    const char* reports = std::getenv("CIRCUIT_BIOME_REPORTS_1_21_8");
    if (!jar) return;
    if (!reports || !*reports) {
        detail::jar_missing().store(true);
        std::cerr << "NOT RUN external pack: CIRCUIT_BIOME_REPORTS_1_21_8 is not set\n";
        return;
    }
    DensityPack pack;
    pack.files.clear();
    pack.files["pack.mcmeta"] = R"({"pack":{"pack_format":81,"description":"No large dripstone"}})";
    pack.files["data/minecraft/worldgen/configured_feature/large_dripstone.json"] = R"({"type":"minecraft:no_op","config":{}})";
    pack.save();
    const auto load = [&](std::vector<std::filesystem::path> extra) {
        const auto data = server::load_server_data(bundle, {jar, std::move(extra), reports});
        require(data.has_value(), data ? "" : data.error());
        const auto world = server::read_spatial_preset(bundle, *data->packs, "minecraft:normal", 20261223, true,
                                                       gameplay::ClimateTies::column, true);
        require(world.has_value(), world ? "" : world.error());
        return *world;
    };
    const auto stone = [&](const gameplay::Terrain& world, BlockPos p) {
        const auto cells = world.column(chunk_of(p));
        const auto cell = cells[static_cast<std::size_t>((p.y - bundle.world.min_y) * 256 + (p.z & 15) * 16 + (p.x & 15))];
        return registry::game_name(*registry::block_of(gameplay::physics::registry_state_of(world.palette()[cell]).value())) ==
               "dripstone_block";
    };
    const auto plain = load({}), changed = load({pack.root});
    const BlockPos middle{746, 8, 916};
    require(stone(*plain, middle) && !stone(*changed, middle), "the pack's feature replaces the built-in one");
    const auto before = plain->column({0, 0}), after = changed->column({0, 0});
    for (std::size_t i = 0; i < before.size(); ++i)
        require(plain->palette()[before[i]] == changed->palette()[after[i]], "a column without the feature stays");
}
CIRCUIT_TEST("the default preset of both official jars loads with its features and structures") {
    stock("minecraft:normal");
}
CIRCUIT_TEST("the large biomes preset of both official jars loads with its features and structures") {
    stock("minecraft:large_biomes");
}
CIRCUIT_TEST("the amplified preset of both official jars loads with its features and structures") {
    stock("minecraft:amplified");
}
} // namespace
} // namespace circuit::test
