// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/density_pack.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/item_argument.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <cmath>

namespace circuit::test {
namespace {

// An authored pool, not a recording. This also checks which failed tests
// and empty results advance the stream, independently of its distribution.
template<class Random>
std::vector<ItemStack> expected(Random& random, bool shears, bool silk, int fortune, float radius) {
    if (radius > 1 && random.next_float() > 1.f / radius) return {};
    const bool stick = !shears && random.next_float() < .5f;
    const int first = silk ? 5 : 1;
    const int ticket = shears ? 0 : random.next_int(first + (stick ? 3 : 0) + 2);
    ItemStack item{};
    if (ticket < first) {
        if (silk) item = {items::diamond, 1};
        else {
            int count = 2 + random.next_int(3);
            if (fortune) count *= std::max(1, random.next_int(fortune + 2));
            item = {items::apple, static_cast<std::uint8_t>(count)};
        }
    } else if (stick && ticket < first + 3) {
        item.item = items::stick;
        for (int i = 0; i < 2; ++i) item.count += random.next_float() < .5f;
    } else return {};
    if (random.next_float() < .25f) ++item.count;
    if (item.count > 5) item.count = 5;
    if (radius > 1) {
        const auto n = item.count;
        item.count = 0;
        for (int i = 0; i < n; ++i) item.count += random.next_float() <= 1.f / radius;
    }
    return {item};
}

void sample(const GameData& game, const loot::Table& table, ItemStack tool, bool silk, int fortune, float radius) {
    auto sequence = RandomSequence::create(-109, table.sequence_hash, {});
    auto cursor = sequence;
    const bool shears = tool.item == items::shears;
    loot::BreakContext ctx{{}, tool, [&](auto id) { return game.enchantment_level(tool, id); }, &sequence, {}, true};
    ctx.explosion_radius = radius;
    constexpr int samples = 16384;
    int apples = 0, sticks = 0, empty = 0, surviving = 0, units = 0;
    for (int i = 0; i < samples; ++i) {
        const auto result = loot::drops(table, ctx);
        const auto want = expected(cursor, shears, silk, fortune, radius);
        require(result && *result == want && cursor == sequence, "weighted yield and next sequence state");
        if (result->empty()) {
            ++empty;
            continue;
        }
        const auto& stack = result->front();
        apples += stack.item == items::apple;
        sticks += stack.item == items::stick;
        surviving += stack.count != 0;
        units += stack.count;
    }
    // Six standard errors. A count of units has a wider spread than a
    // Bernoulli indicator (at most five units per roll).
    const auto near = [](int count, double p, double sigma = .5) {
        return std::abs(count - samples * p) < 6 * sigma * std::sqrt(samples);
    };
    if (radius > 1) {
        // One survival trial for the pool. A further independent trial per
        // unit, with mean 3.25 apples and 1.25 sticks before decay.
        require(near(empty, .875) && near(units, 4.5 / 64.) && surviving > 0, "two different explosion tests");
    } else if (shears) require(apples == samples, "only one eligible entry");
    else if (silk) require(!apples && near(sticks, .15) && near(empty, .1 + 1. / 7.), "silk branch has weight five");
    else {
        // Half of the rolls have weights 1:3:2 and half 1:0:2.
        require(near(apples, .25) && near(sticks, .25) && near(empty, .5), "conditional weights");
        if (fortune == 0) require(near(units, 1.125, 1.5), "uniform and binomial means with the pool bonus");
    }
}

void breaks(const contracts::VersionBundle& bundle, const std::shared_ptr<const GameData>& game,
            const loot::Table& table, const ItemStack& silk, const ItemStack& fortune) {
    constexpr std::uint64_t seed = 57;
    runtime::EngineOptions options;
    options.data = game;
    WorldDump initial;
    initial.entity_namespace = {77, 78};
    initial.next_entity_id = 1;
    auto strict = runtime::strict_engine_factory()(bundle, seed, options, &initial);
    auto oracle = oracle::oracle_engine_factory()(bundle, seed, options, &initial);
    Admissions admit;
    const auto step = [&](std::vector<CommandBody> commands) {
        const auto batch = admit(std::move(commands));
        strict->advance(batch);
        oracle->advance(batch);
        require(strict->trace() == oracle->trace() && strict->changes() == oracle->changes() &&
                strict->dump() == oracle->dump(), "weighted drops, draws and changes agree each tick");
    };
    step({ticket(1, {}, 0), SetGameRule{"randomTickSpeed", 0}});
    constexpr PlayerKey alex{7, 19};
    step({PlayerPresence{alex, {8.5, 32, 8.5}}, PlayerMode{alex, 0}});
    auto random = RandomSequence::create(seed, table.sequence_hash, {});
    const auto dirt = registry_block("minecraft:dirt");
    for (int i = 0; i < 12; ++i) {
        const BlockPos pos{2 + 4 * (i % 3), 32, 2 + 4 * (i / 3)};
        const ItemStack tools[]{ItemStack{}, silk, fortune, {items::shears, 1}};
        const auto& tool = tools[i % 4];
        step({place(pos, dirt), SetPlayerSlot{alex, 36, tool}});
        const auto before = strict->dump().next_entity_id;
        step({PlayerBreak{alex, pos, true}});
        auto want = expected(random, i % 4 == 3, i % 4 == 1, i % 4 == 2 ? 3 : 0, 0);
        std::erase_if(want, &ItemStack::empty);
        const auto after = strict->dump();
        std::vector<ItemStack> made;
        for (const auto& e : after.overworld().entities)
            if (e.id.value >= before && e.kind == EntityKind::item) made.push_back(e.item().stack);
        require(state_at(after, pos).is_air() && made == want,
                std::format("survival break {} left state {} and {} stacks, expected {}", i,
                            state_at(after, pos).raw(), made.size(), want.size()));
        const auto& streams = after.overworld().sequences;
        require(std::ranges::find(streams, std::pair{table.sequence, random}) != streams.end(), "named cursor recorded");
        if (i == 5) {
            strict = runtime::strict_engine_factory()(bundle, seed, options, &after);
            oracle = oracle::oracle_engine_factory()(bundle, seed, options, &after);
        }
    }
}

CIRCUIT_TEST("weighted block loot filters entries before selection and advances only the selected functions") {
    DensityPack pack;
    const std::string path = "data/minecraft/loot_table/blocks/";
    std::ifstream in(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/loot/weighted-block.json");
    require(in.good(), "weighted block input");
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    pack.files = {{"pack.mcmeta", pack.files.at("pack.mcmeta")}, {path + "dirt.json", text}, {path + "gravel.json", text}};
    pack.replace((path + "gravel.json").c_str(), R"("random_sequence": "lab:weighted",)", "");
    for (const auto& [name, weight] : std::map<std::string, std::string>{{"andesite", "-1"}, {"diorite", "1.5"}, {"tuff", "1e300"}}) {
        pack.files[path + name + ".json"] = text;
        pack.replace((path + name + ".json").c_str(), R"("weight": 5)", R"("weight": )" + weight);
    }
    pack.save();
    for (const auto* version : {"java-1.21.4", "java-1.21.8"}) {
        const auto& b = **BundleRegistry::select_for_replay(version, portal_rules);
        const auto* jar = official_jar(b.protocol == 769 ? "CIRCUIT_VANILLA_JAR_1_21_4" : "CIRCUIT_VANILLA_JAR_1_21_8");
        if (!jar) continue;
        const auto data = server::load_server_data(b, {jar, {pack.root}}).value();
        const auto& game = *data.game;
        const auto tool = [&](std::string_view enchantment) {
            const auto arg = b.protocol == 769 ? std::format("iron_shovel[enchantments={{levels:{{{}}}}}]", enchantment)
                                               : std::format("iron_shovel[enchantments={{{}}}]", enchantment);
            return server::item_argument(arg, *protocol::ContentTables::for_protocol(b.protocol),
                *protocol::ComponentCodec::for_protocol(b.schema.component_schema), data.components).value().stack;
        };
        const auto silk = tool("silk_touch:1"), fortune = tool("fortune:3");
        const auto& table = game.block_loot.at(*registry::find_block(b.schema.content_release, "minecraft:dirt"));
        require(table.sequence == "lab:weighted" && data.loot.refused.at("invalid entry weight") == 3, "weight bounds");
        sample(game, table, {}, false, 0, 0);
        sample(game, table, silk, true, 0, 0);
        sample(game, table, fortune, false, 3, 0);
        sample(game, table, {items::shears, 1}, false, 0, 0);
        sample(game, table, {}, false, 0, 4);
        breaks(b, data.game, table, silk, fortune);
        const auto& unnamed = game.block_loot.at(*registry::find_block(b.schema.content_release, "minecraft:gravel"));
        loot::BreakContext ctx;
        require(!loot::drops(unnamed, ctx), "a required draw has no source");
        LevelRandom level(57), check(57);
        ctx.level_random = &level;
        for (int i = 0; i < 128; ++i) {
            const auto got = loot::drops(unnamed, ctx);
            require(got && *got == expected(check, false, false, 0, 0) && level == check, "unnamed stream");
        }
        ctx.luck = 4;
        for (int i = 0; i < 128; ++i) {
            const auto got = loot::drops(unnamed, ctx);
            require(got && got->size() <= 3 && std::ranges::all_of(*got, [](auto s) { return s.item == items::apple; }),
                    "luck excludes zero-weight entries even on bonus rolls");
        }
    }
}
} // namespace
} // namespace circuit::test
