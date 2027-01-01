// SPDX-License-Identifier: AGPL-3.0-only
#include "avatar_fixture.hpp"
#include "probe.hpp"
#include "../../src/gameplay/places.hpp"
#include "../../src/server/functions.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/view/command_help.hpp"
#include "../oracle/oracle_engine.hpp"
#include <circuit/data/packs.hpp>

namespace circuit::test::avatar {
namespace {
namespace places = gameplay::places;
using auth::Json;

BlockState cell(const VersionBundle& bundle, std::string_view text) {
    const auto open = text.find('[');
    std::vector<registry::Property> wanted;
    if (open != text.npos) {
        auto rest = text.substr(open + 1, text.size() - open - 2);
        while (!rest.empty()) {
            const auto end = std::min(rest.find(','), rest.size());
            const auto part = rest.substr(0, end);
            wanted.emplace_back(part.substr(0, part.find('=')), part.substr(part.find('=') + 1));
            rest.remove_prefix(std::min(end + 1, rest.size()));
        }
    }
    const auto block = registry::find_block(bundle.schema.content_release, text.substr(0, open));
    require(block.has_value(), "no block " + std::string(text));
    const auto state = registry::state_of(*block, wanted);
    require(state.has_value(), "no state " + std::string(text));
    return BlockState::registered(*state);
}

struct Layout {
    std::string_view name;
    BlockPos from;
    std::vector<BlockPos> cells;
    bool tie{}; // the official choice depends on more than the places
};

const std::vector<Layout>& layouts() {
    static const std::vector<Layout> all{
        {"tie east west", {8, 60, 8}, {{12, 60, 8}, {4, 60, 8}}},
        {"tie west east", {8, 60, 8}, {{4, 60, 8}, {12, 60, 8}}},
        {"tie four sides", {8, 60, 8}, {{8, 60, 12}, {12, 60, 8}, {8, 60, 4}, {4, 60, 8}}, true},
        {"tie four sides, placed the other way", {8, 60, 8}, {{4, 60, 8}, {8, 60, 4}, {12, 60, 8}, {8, 60, 12}}, true},
        {"tie north south", {8, 60, 8}, {{8, 60, 4}, {8, 60, 12}}},
        {"tie south north", {8, 60, 8}, {{8, 60, 12}, {8, 60, 4}}},
        {"tie on a diagonal", {8, 60, 8}, {{5, 60, 4}, {11, 60, 4}, {11, 60, 12}, {5, 60, 12}}},
        {"tie across columns", {16, 60, 8}, {{18, 60, 8}, {14, 60, 8}}},
        {"tie across columns, placed the other way", {16, 60, 8}, {{14, 60, 8}, {18, 60, 8}}},
        {"tie up down", {8, 65, 8}, {{8, 70, 8}, {8, 60, 8}}},
        {"tie down up", {8, 65, 8}, {{8, 60, 8}, {8, 70, 8}}},
        {"higher or farther", {8, 60, 8}, {{8, 68, 8}, {13, 60, 8}}},
        {"at the place", {8, 60, 8}, {{8, 60, 8}}},
        {"200 blocks away", {8, 60, 8}, {{208, 60, 8}}},
        {"255 blocks away", {8, 60, 8}, {{263, 60, 8}}},
        {"256 blocks away", {8, 60, 8}, {{264, 60, 8}}},
        {"257 blocks away", {8, 60, 8}, {{265, 60, 8}}},
        {"270 blocks away", {8, 60, 8}, {{278, 60, 8}}},
        // None of the columns here is loaded.
        {"100 blocks away, not loaded", {8, 60, 8}, {{108, 60, 8}}},
        {"250 blocks away, not loaded", {8, 60, 8}, {{258, 60, 8}}},
    };
    return all;
}

WorldDump field(const std::vector<std::pair<BlockPos, BlockState>>& cells) {
    WorldDump world;
    world.next_entity_id = 1;
    world.entity_namespace = ns;
    auto& overworld = world.level(level);
    std::map<BlockPos, std::uint32_t> blocks;
    std::set<ChunkPos> columns;
    for (const auto& [at, state] : cells) {
        blocks[at] = state.raw();
        columns.insert(chunk_of(at));
    }
    for (const auto& pos : columns) overworld.chunks.push_back({.pos = pos, .generation = 1});
    overworld.blocks.assign(blocks.begin(), blocks.end());
    return world;
}

struct Query {
    std::optional<server::StructureAnswer> answer;
    std::string key, name, registry;
    std::optional<std::size_t> cursor;
};

Query ask(const VersionBundle& bundle, const WorldDump& world, BlockPos from, const std::string& name,
          const data::DataPacks* packs, const runtime::EngineFactory& factory = runtime::strict_engine_factory()) {
    const auto engine = factory(bundle, 0, {}, &world);
    const server::Functions functions;
    server::Scoreboard board;
    const std::map<std::string, std::int32_t> rules;
    const std::array online{server::CommandPlayer{{1, 1}, "Alice", {3.5, 64, 7.5}, 1}};
    server::CommandSource source{from, bundle, {}, rules, *engine, 0, 1, false, level, &board, {true, "Alice", online}};
    source.packs = packs;
    Query result;
    server::CommandSource::ItemError error;
    source.item_error = &error;
    source.answer_structure = [&](const auto& value) { result.answer = value; return true; };
    CommandQueue queue;
    (void)functions.execute("locate poi " + name, source, queue);
    result.key = error.key;
    result.name = error.name;
    result.registry = error.registry;
    result.cursor = error.cursor;
    return result;
}

std::string difference(const Json& wanted, const std::optional<server::StructureAnswer>& got) {
    const auto text = got ? std::format("{} {} {} {}", got->label, got->coordinates.x, got->coordinates.z, got->distance) : "nothing";
    std::string recorded = "nothing";
    if (wanted.kind() == Json::Kind::array) {
        const auto& v = wanted.items();
        recorded = std::format("{} {} {} {}", v[0].as_string(), v[1].as_string(), v[3].as_string(), v[4].as_string());
    }
    return text == recorded ? "" : std::format("{} instead of {}", text, recorded);
}

void replay(const std::string& version) {
    const auto& bundle = **BundleRegistry::select_for_replay("java-" + version, portal_rules);
    const auto names = server::point_of_interest_names(bundle.protocol);
    std::shared_ptr<const data::DataPacks> packs;
    if (const auto* jar = official_jar(bundle.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8"))
        packs = std::make_shared<const data::DataPacks>(*server::load_server_data(bundle, {jar, {}}).value().packs);
    const auto lodestone = cell(bundle, "lodestone");

    replay_probe("villages/places", version, [&](const std::string& scene, const Json& value) -> std::string {
        if (scene == "types") {
            std::set<std::string> known, seen;
            for (const auto name : names) known.emplace(name.substr(10));
            for (const auto& v : value.items()) seen.insert(v.as_string());
            return known == seen ? "" : "other types";
        }
        if (scene.starts_with("block ")) {
            const auto type = places::type_of(cell(bundle, scene.substr(6)));
            std::string found, recorded;
            for (std::size_t i = 0; i < places::names.size(); ++i)
                if (type >> i & 1) found += places::names[i];
            for (const auto& [name, answer] : value.members()) recorded += name;
            return found == recorded ? "" : std::format("\"{}\" instead of \"{}\"", found, recorded);
        }
        if (const auto at = std::ranges::find(layouts(), scene, &Layout::name); at != layouts().end()) {
            std::vector<std::pair<BlockPos, BlockState>> cells;
            for (const auto p : at->cells) cells.emplace_back(p, lodestone);
            const auto world = field(cells);
            const auto got = ask(bundle, world, at->from, "lodestone", nullptr);
            const auto oracle = ask(bundle, world, at->from, "lodestone", nullptr, oracle::oracle_engine_factory());
            if (got.answer.has_value() != oracle.answer.has_value() ||
                (got.answer && got.answer->coordinates != oracle.answer->coordinates)) return "the oracle finds another one";
            if (!got.answer && got.key != "commands.locate.poi.not_found") return "no message";
            if (at->tie) return got.answer && got.answer->distance == 4 ? "" : "no nearest one";
            return difference(value.items()[0], got.answer);
        }
        if (scene == "across a corner") {
            std::size_t i = 0;
            for (const int n : {181, 189, 190})
                if (auto d = difference(value.items()[i++], ask(bundle, field({{{n, 60, n}, lodestone}}), {8, 60, 8}, "lodestone", nullptr).answer);
                    !d.empty()) return d;
            return {};
        }
        if (scene == "tags") {
            if (!packs) return {};
            auto cells = [&](bool bell) {
                std::vector<std::pair<BlockPos, BlockState>> out{{{8, 60, 8}, cell(bundle, "loom")}, {{10, 60, 8}, cell(bundle, "beehive")}};
                if (bell) out.emplace_back(BlockPos{9, 60, 8}, cell(bundle, "bell"));
                return field(out);
            };
            constexpr std::array<std::string_view, 7> tags{"acquirable_job_site", "village", "bee_home", "village",
                                                           "acquirable_job_site", "village", "bee_home"};
            for (std::size_t i = 0; i < tags.size(); ++i)
                if (auto d = difference(value.items()[i], ask(bundle, cells(i < 4), {i == 3 ? 10 : 4, 60, 8},
                                                             "#" + std::string(tags[i]), packs.get()).answer); !d.empty()) return d;
            return {};
        }
        if (scene == "unknown type" || scene == "unknown tag") {
            const bool tag = scene == "unknown tag";
            const auto got = ask(bundle, field({}), {8, 60, 8}, tag ? "#nothing" : "nothing", packs.get());
            return !got.answer && got.name == "minecraft:nothing" && got.registry == "minecraft:point_of_interest_type" &&
                   got.key == (tag ? "argument.resource_tag.not_found" : "argument.resource.not_found") &&
                   got.cursor == std::string_view("locate poi ").size() + (tag ? 8 : 7) ? "" : "another failure";
        }
        return "unknown scene";
    });
}

CIRCUIT_TEST("the places probe compares the blocks that are points of interest and which one is nearest (1.21.4)") { replay("1.21.4"); }
CIRCUIT_TEST("the places probe compares the blocks that are points of interest and which one is nearest (1.21.8)") { replay("1.21.8"); }
} // namespace
} // namespace circuit::test::avatar
