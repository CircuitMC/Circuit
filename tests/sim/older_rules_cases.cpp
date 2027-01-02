// SPDX-License-Identifier: AGPL-3.0-only
// What changed under the current rules only. The pinned values of the older
// rule sets come from a build made before the change.
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <array>
#include <format>

namespace {
using namespace circuit::test;
constexpr auto overworld = DimensionId::overworld, nether = DimensionId::the_nether;
constexpr PlayerKey user{9, 9};
constexpr std::string_view first_rules{}; // those that a version selects by itself
const std::string table_name = "minecraft:blocks/clay";
constexpr SequenceIdHash table_hash{0x1122334455667788ULL, 0x99aabbccddeeff00ULL};

const VersionBundle& rules_of(std::string_view rules) {
    return rules.empty() ? **BundleRegistry::select_for_simulation("java-1.21.8") : **BundleRegistry::select_for_replay("java-1.21.8", rules);
}
struct Pinned {
    std::string_view rules;
    std::uint64_t recipes, sequences;
};
constexpr std::array pinned{
    Pinned{first_rules, 0xb05962a2fbf50438ULL, 0x39fae2ceba21ac98ULL},
    Pinned{identity_rules, 0x676e30d58f71ec05ULL, 0x68ea81cd891fb341ULL},
    Pinned{player_rules, 0x676e30d58f71ec05ULL, 0xc855dd3c28779896ULL},
};
// All rule sets that gave another value, together.
struct Changes {
    std::string text{};
    void compare(std::string_view rules, std::uint64_t is, std::uint64_t Pinned::*was) {
        for (const auto& pin : pinned)
            if (pin.rules == rules && pin.*was != is) text += std::format(" [{}] {:#x} instead of {:#x};", rules, is, pin.*was);
    }
    void done() const { require(text.empty(), "changed:" + text); }
};
std::uint16_t item(std::string_view name) { return *items::by_name(name); }

std::shared_ptr<const GameData> packs() {
    auto data = std::make_shared<GameData>();
    const recipes::Ingredient either{{item("minecraft:pumpkin"), item("minecraft:sugar")}};
    data->crafting = {{recipes::Recipe::Kind::shaped, "test:rod", 1, 2, {either, either}, {item("minecraft:stick"), 1}}};
    loot::Entry balls{.kind = loot::Entry::Kind::item, .item = items::clay_ball};
    balls.functions = {{.kind = loot::Function::Kind::set_count, .count = loot::Number{.kind = loot::Number::Kind::uniform, .min = 1, .max = 60}}};
    loot::Table table;
    table.pools.emplace_back().entries = {balls};
    table.sequence = table_name;
    table.sequence_hash = table_hash;
    data->block_loot[*registry::find_block("1.21.8", "minecraft:clay")] = std::move(table);
    return data;
}

struct Pair {
    const VersionBundle& bundle;
    circuit::runtime::EngineOptions options;
    std::unique_ptr<circuit::runtime::Engine> strict, oracle;
    Admissions admit;

    explicit Pair(std::string_view rules, const WorldDump* state = nullptr) : bundle(rules_of(rules)) {
        WorldDump fresh;
        fresh.next_entity_id = 1;
        if (persistent_rules(bundle.rules->id)) fresh.entity_namespace = circuit::entity::Uuid{27, 51};
        if (!state) state = &fresh;
        options.data = packs();
        strict = circuit::runtime::strict_engine_factory()(bundle, 7, options, state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 7, options, state);
    }
    WorldDump step(std::vector<CommandBody> input = {}, DimensionId level = overworld) {
        const auto batch = admit(std::move(input), [&](std::size_t) { return level; });
        strict->advance(batch);
        oracle->advance(batch);
        auto state = strict->dump();
        require(state == oracle->dump() && strict->trace() == oracle->trace() && strict->persistence() == oracle->persistence(),
                "both engines agree");
        for (const auto& r : of_kind(strict->events(), TraceKind::command_rejected))
            require(false, std::format("tick {} refuses a command: {} {} {}", state.time, r.a, r.b, r.c));
        return state;
    }
};

// Who breaks blocks in a dimension: later rules want them to be there.
PlayerKey miner(DimensionId level) { return {9, level == nether ? 10u : 9u}; }
void arrive(Pair& p, DimensionId level) {
    p.step({ticket(level == nether ? 2 : 1, {}, 2)}, level);
    if (has_player_rules(p.bundle.rules->id))
        p.step({PlayerPresence{miner(level), {8.5, 64, 2.5}}, PlayerMode{miner(level), 0}}, level);
}

CIRCUIT_TEST("only the current rules keep a grid that cannot hold the placed recipe once more") {
    const ItemStack pumpkin{item("minecraft:pumpkin"), 1}, sugar{item("minecraft:sugar"), 1};
    Changes changes;
    for (const auto rules : {first_rules, identity_rules, player_rules, portal_rules}) {
        Pair p(rules);
        p.step({ticket(1, {}, 2), SetGameRule{"randomTickSpeed", 0}});
        std::uint64_t seen{};
        for (const bool all : {false, true}) for (const bool turned : {false, true}) {
            p.step({SetPlayerSlot{user, 1, turned ? sugar : pumpkin}, SetPlayerSlot{user, 3, turned ? pumpkin : sugar}});
            const auto state = p.step({PlaceRecipe{user, std::nullopt, 0, 0, all}});
            const auto& slots = state.players.at(0).slots;
            seen = seen * 31 + digest(state);
            const bool kept = slots[1] == (turned ? sugar : pumpkin) && slots[3] == (turned ? pumpkin : sugar);
            if (rules == portal_rules && !kept) changes.text += " the current rules take the grid apart;";
            if (rules != portal_rules) continue;
            const auto again = p.step({PlaceRecipe{user, std::nullopt, 0, 0, all}});
            require(again.players == state.players && of_kind(p.strict->trace(), TraceKind::recipe_ghost).empty(), "nor does a second request");
        }
        changes.compare(rules, seen, &Pinned::recipes);
    }
    changes.done();
}

CIRCUIT_TEST("only the current rules share the loot sequences between dimensions") {
    const auto clay = registry_block("minecraft:clay");
    Changes changes;
    for (const auto rules : {first_rules, identity_rules, player_rules, portal_rules}) {
        Pair p(rules);
        std::uint64_t seen{};
        p.step({SetGameRule{"randomTickSpeed", 0}});
        if (has_player_rules(p.bundle.rules->id)) p.step({SetGameRule{"doMobSpawning", 0}});
        for (const auto level : {overworld, nether}) {
            arrive(p, level);
            p.step({place({4, 64, 4}, clay), place({8, 64, 8}, clay)}, level);
        }
        for (const auto at : {BlockPos{4, 64, 4}, BlockPos{8, 64, 8}}) for (const auto level : {overworld, nether})
            seen = seen * 31 + digest(p.step({PlayerBreak{miner(level), at, true}}, level));
        const auto state = p.step();
        auto once = RandomSequence::create(7, table_hash, {});
        const auto draw = [&] { (void)once.next_int(60); };
        require(!state.overworld().sequences.empty(), "the overworld drew");
        if (rules == portal_rules) {
            for (int i = 0; i < 4; ++i) draw();
            if (state.overworld().sequences.at(0).second != once || !state.level(nether).sequences.empty())
                changes.text += " not four draws from one sequence;";
        } else {
            draw(), draw();
            if (state.overworld().sequences.at(0).second != once || state.level(nether).sequences != state.overworld().sequences)
                changes.text += std::format(" [{}] not two draws in each dimension;", rules);
        }
        changes.compare(rules, seen, &Pinned::sequences);
    }
    changes.done();
}

// Earlier builds saved sequences with the Nether and the End, too. Such a
// world opens and saves with them, but every dimension draws from those of
// the overworld.
CIRCUIT_TEST("a saved world with sequences in two dimensions continues those of the overworld") {
    WorldDump before;
    before.next_entity_id = 1;
    before.entity_namespace = circuit::entity::Uuid{27, 51};
    const RandomSequence ours{17, 35}, theirs{99, 3};
    for (const auto level : {overworld, nether}) {
        before.level(level).random = 13;
        before.level(level).random_tick = 51;
        before.level(level).sequences.emplace_back(table_name, level == nether ? theirs : ours);
    }
    before.level(nether).sequences.emplace_back("minecraft:blocks/only_here", theirs);
    canonicalize(before);
    const auto reopened = [](const WorldDump& state) {
        const auto file = circuit::storage::encode_checkpoint({"java-1.21.8", std::string(portal_rules), 0, state, {}});
        const auto back = circuit::storage::decode_checkpoint(file);
        require(back && back->state == state, back ? "the file keeps every sequence" : back.error());
        return back->state;
    };
    const auto read = reopened(before);
    Pair p(portal_rules, &read);
    p.step({SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}});
    arrive(p, nether);
    p.step({place({4, 64, 4}, registry_block("minecraft:clay"))}, nether);
    const auto after = p.step({PlayerBreak{miner(nether), {4, 64, 4}, true}}, nether);
    auto next = ours;
    const auto count = next.next_int(60) + 1;
    require(after.overworld().sequences.at(0).second == next, "the Nether advances the overworld's sequence");
    require(after.level(nether).sequences == before.level(nether).sequences, "its own stay as they were saved");
    const auto& dropped = after.level(nether).entities;
    require(dropped.size() == 1 && dropped.front().saved_stack() == ItemStack{items::clay_ball, static_cast<std::uint8_t>(count)},
            "and drops what that sequence gives");
    const auto saved = reopened(after);
    Pair again(portal_rules, &saved);
    require(again.step() == p.step(), "the world runs on after another start");
}
} // namespace
