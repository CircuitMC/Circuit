// SPDX-License-Identifier: AGPL-3.0-only
// What a generator revision makes of a world does not change any more: a
// world reconstructs its untouched columns, and a column that came out
// differently would not fit the checkpoints and the columns saved beside it.
#include "../../src/server/density_preset.hpp"
#include "../../src/server/generation_guard.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/world_generator.hpp"
#include "survival_day.hpp"
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/physics.hpp>
#include <circuit/gameplay/terrain.hpp>
#include <format>
#include <iostream>
#include <span>
#include <sstream>
#include <string>

namespace circuit::test {
namespace {
using namespace contracts;
using server::GeneratorRevision;
namespace registry = gameplay::registry;

constexpr std::uint64_t seed = 8675309;

gameplay::Terrain::Handle generated(bool older, GeneratorRevision revision) {
    const auto& bundle = **BundleRegistry::select_for_replay(older ? "java-1.21.4" : "java-1.21.8", portal_rules);
    const auto* jar = official_jar(older ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
    const char* reports = official_reports(older ? "CIRCUIT_BIOME_REPORTS_1_21_4" : "CIRCUIT_BIOME_REPORTS_1_21_8");
    if (!jar || !reports) return {};
    auto data = server::load_server_data(bundle, {jar, {}, reports});
    require(data.has_value(), data ? "" : data.error());
    const auto world = server::read_spatial_preset(bundle, *data->packs, "minecraft:normal", seed, true,
                                                   gameplay::ClimateTies::column, true, revision);
    require(world.has_value(), world ? "" : world.error());
    return *world;
}

// The sum that `terrain-dump --digest` prints for a column.
std::uint64_t digest(const gameplay::Terrain& field, ChunkPos column) {
    std::uint64_t sum = 14695981039346656037u;
    const auto palette = field.palette();
    for (const auto cell : field.column(column))
        sum = (sum ^ static_cast<std::uint32_t>(gameplay::physics::registry_state_of(palette[cell]).value())) * 1099511628211u;
    return sum;
}

struct Column {
    DimensionId level;
    ChunkPos at;
    std::uint64_t sum;
};
void same_columns(bool older, GeneratorRevision revision, std::span<const Column> expected) {
    const auto world = generated(older, revision);
    if (!world) return;
    std::string wrong;
    for (const auto& [level, at, sum] : expected)
        if (const auto made = digest(*world->select(level), at); made != sum)
            wrong += " " + std::to_string(static_cast<int>(level)) + "/" + std::to_string(at.x) + "," + std::to_string(at.z) +
                     " " + std::to_string(made);
    require(wrong.empty(), "columns of revision " + std::to_string(static_cast<int>(revision)) + " changed:" + wrong);
}
// Columns that the next revision changes.
constexpr Column third_older[]{
    {DimensionId::overworld, {1, 20}, 8856035729223436589u},
    {DimensionId::overworld, {5, 14}, 8009276979695162299u},
    {DimensionId::overworld, {9, 22}, 9412235540426508737u},
    {DimensionId::overworld, {13, 3}, 4421970914270343097u},
    {DimensionId::overworld, {16, 7}, 14525265376047796899u},
    {DimensionId::overworld, {19, 10}, 9126197607863808831u},
    {DimensionId::overworld, {22, 11}, 14878996272860235088u},
    {DimensionId::the_nether, {6, 1}, 10836945271997786087u},
    {DimensionId::the_nether, {12, 5}, 8828207759871688099u},
    {DimensionId::the_nether, {17, 0}, 14666218624438737610u},
    {DimensionId::the_nether, {22, 8}, 2840367730781824174u},
    {DimensionId::the_nether, {106, 110}, 4516269680306987261u},
    {DimensionId::the_nether, {111, 101}, 7860812918704660054u},
};
constexpr Column third_newer[]{
    {DimensionId::overworld, {2, 15}, 15784224854215876998u},
    {DimensionId::overworld, {8, 0}, 18120393321958147946u},
    {DimensionId::overworld, {13, 0}, 3613886105005589821u},
    {DimensionId::overworld, {17, 15}, 2024723090304756428u},
    {DimensionId::overworld, {22, 3}, 4630062342793233644u},
    {DimensionId::overworld, {404, -388}, 117489612047065985u},
    {DimensionId::overworld, {412, -399}, 2462919878129362269u},
    {DimensionId::the_nether, {6, 1}, 10836945271997786087u},
    {DimensionId::the_nether, {12, 5}, 8828207759871688099u},
    {DimensionId::the_nether, {17, 0}, 14666218624438737610u},
    {DimensionId::the_nether, {22, 8}, 2840367730781824174u},
    {DimensionId::the_nether, {106, 110}, 4516269680306987261u},
    {DimensionId::the_nether, {111, 101}, 7860812918704660054u},
};

// What both official runs of this seed made, in opposite orders of loading,
// and what the revisions before `placement` did otherwise: some cells for each
// of its rules. Both releases agree on them.
struct Cell {
    DimensionId level;
    BlockPos at;
    std::string_view block, rule;
};
constexpr Cell recorded[]{
    {DimensionId::overworld, {364, 36, 112}, "seagrass", "seagrass draws its height in two steps"},
    {DimensionId::overworld, {371, 37, 105}, "tall_seagrass", "seagrass draws its height in two steps"},
    {DimensionId::overworld, {348, 38, 110}, "kelp_plant", "kelp follows the seagrass that stands"},
    {DimensionId::overworld, {240, 48, 80}, "kelp_plant", "kelp follows the seagrass that stands"},
    {DimensionId::overworld, {16, -2, 72}, "glow_lichen", "glow lichen looks one cell around its start"},
    {DimensionId::overworld, {22, -36, 30}, "glow_lichen", "glow lichen looks one cell around its start"},
    {DimensionId::overworld, {72, -24, 125}, "lava", "a lava spring keeps the low end of its range"},
    {DimensionId::overworld, {323, -39, 180}, "lava", "a lava spring keeps the low end of its range"},
    {DimensionId::overworld, {377, 12, 215}, "stone", "underwater magma lies less deep"},
    {DimensionId::overworld, {374, 17, 200}, "stone", "underwater magma lies less deep"},
    {DimensionId::overworld, {164, 61, 296}, "dirt", "dirt stays dirt under a flooded carving"},
    {DimensionId::overworld, {295, 59, 179}, "dirt", "dirt stays dirt under a flooded carving"},
    {DimensionId::the_nether, {272, 21, 210}, "nether_bricks", "a fortress room"},
    {DimensionId::the_nether, {268, 18, 210}, "nether_bricks", "a fortress room"},
    {DimensionId::the_nether, {297, 41, 119}, "crimson_stem", "a forest plant or fungus stands at a site drawn before the others grow"},
    {DimensionId::the_nether, {193, 68, 113}, "nether_wart_block", "a forest plant or fungus stands at a site drawn before the others grow"},
    {DimensionId::the_nether, {1797, 19, 1807}, "basalt", "a basalt column"},
    {DimensionId::the_nether, {1712, 23, 1776}, "basalt", "a basalt column"},
    {DimensionId::the_nether, {1773, 6, 1831}, "lava", "a delta and its rim"},
    {DimensionId::the_nether, {1753, 26, 1720}, "lava", "a delta and its rim"},
    // A mineshaft, as in every revision.
    {DimensionId::overworld, {6496, -54, -6187}, "oak_planks", "a mineshaft"},
    {DimensionId::overworld, {6496, -53, -6192}, "rail", "a mineshaft"},
    {DimensionId::overworld, {6497, -47, -6190}, "cobweb", "a mineshaft"},
};
void placed(bool older) {
    // A pass that throws leaves its part out and the world goes on, so a fault
    // in a rule shows in this count or not at all.
    const auto lost = server::parts_left_out();
    const auto world = generated(older, GeneratorRevision::latest);
    if (!world) return;
    for (const auto& [level, at, block, rule] : recorded) {
        const auto& field = *world->select(level);
        const auto column = field.column(chunk_of(at));
        const auto i = static_cast<std::size_t>((at.y - field.shape().min_y) * 256 + (at.z & 15) * 16 + (at.x & 15));
        const auto made = registry::game_name(*registry::block_of(
            gameplay::physics::registry_state_of(field.palette()[column[i]]).value()));
        require(made == block, std::format("{}: {} instead of {} at {} {} {}", rule, made, block, at.x, at.y, at.z));
    }
    require(server::parts_left_out() == lost, "no structure or feature is left out");
}
} // namespace

CIRCUIT_TEST("the newest generator revision of 1.21.4 places the recorded blocks and leaves nothing out") { placed(true); }
CIRCUIT_TEST("the newest generator revision of 1.21.8 places the recorded blocks and leaves nothing out") { placed(false); }

CIRCUIT_TEST("columns of generator revision 3 stay what they were in 1.21.4") {
    same_columns(true, GeneratorRevision::vegetation, third_older);
}
CIRCUIT_TEST("columns of generator revision 3 stay what they were in 1.21.8") {
    same_columns(false, GeneratorRevision::vegetation, third_newer);
}

CIRCUIT_TEST("a structure pass that fails is reported with its place and reason and counted each time") {
    struct Heard {
        std::ostringstream text;
        std::streambuf* before = std::clog.rdbuf(text.rdbuf());
        ~Heard() { std::clog.rdbuf(before); }
    } heard;
    const server::SkipLog log;
    const auto lost = server::parts_left_out();
    for (int i = 0; i < 12; ++i) log("structure mineshaft", {i, -3}, "out of range");
    require(server::parts_left_out() == lost + 12, "every failure counts");
    const auto text = heard.text.str();
    require(text == "world generation: structure mineshaft left out at chunk 0 -3: out of range\n"
                    "world generation: structure mineshaft left out at chunk 9 -3: out of range (10 times so far)\n", text);
}
} // namespace circuit::test
