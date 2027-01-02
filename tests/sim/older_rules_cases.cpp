// SPDX-License-Identifier: AGPL-3.0-only
// What changed under the current rules only. The pinned values of the older
// rule sets come from a build of 681aa646, the last state released before.
#include "../support/check.hpp"
#include "../support/engine_under_test.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/game_data.hpp>
#include <circuit/storage/checkpoint.hpp>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <limits>
#include <mutex>
#include <thread>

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
    std::uint64_t recipes, sequences, menus, bare;
};
constexpr std::array pinned{
    Pinned{first_rules, 0xb05962a2fbf50438ULL, 0x39fae2ceba21ac98ULL, 0x70e3210add8bd241ULL, 0x2c8bdd4779527553ULL},
    Pinned{identity_rules, 0x676e30d58f71ec05ULL, 0x68ea81cd891fb341ULL, 0xd0062307d1cc8374ULL, 0x82ed31425a32e76cULL},
    Pinned{player_rules, 0x676e30d58f71ec05ULL, 0xc855dd3c28779896ULL, 0xd7837c2dde1f3598ULL, 0x5e90cf8267400ecaULL},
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

    explicit Pair(std::string_view rules, const WorldDump* state = nullptr, std::shared_ptr<const GameData> data = packs()) : bundle(rules_of(rules)) {
        WorldDump fresh;
        fresh.next_entity_id = 1;
        if (persistent_rules(bundle.rules->id)) fresh.entity_namespace = circuit::entity::Uuid{27, 51};
        if (!state) state = &fresh;
        options.data = std::move(data);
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
            require(false, std::format("{}: tick {} refuses a command: {} {} {}", bundle.rules->id, state.time, r.a, r.b, r.c));
        return state;
    }
};

// What the smithing table and the recipe book were not asked before.
std::shared_ptr<const GameData> workshop() {
    auto data = std::make_shared<GameData>();
    const auto one = [](std::string_view name) { return recipes::Ingredient{{item(name)}}; };
    data->crafting = {{recipes::Recipe::Kind::shapeless, "test:b", 0, 0, {one("minecraft:pumpkin")}, {item("minecraft:pumpkin_seeds"), 4}},
                      {recipes::Recipe::Kind::shaped, "test:c", 1, 2, {one("minecraft:sugar"), one("minecraft:sugar")}, {item("minecraft:stick"), 1}}};
    recipes::Smithing trim;
    trim.kind = recipes::Smithing::Kind::trim;
    trim.id = "test:trim";
    trim.template_item = one("minecraft:pumpkin");
    trim.base = one("minecraft:iron_boots");
    trim.addition = one("minecraft:sugar");
    trim.pattern = "minecraft:coast";
    data->smithing = {trim};
    data->smithing_template = {item("minecraft:pumpkin")};
    data->smithing_base = {item("minecraft:iron_boots")};
    data->smithing_addition = {item("minecraft:sugar")};
    data->trimmed = [](const ComponentPatch&, std::string_view material, std::string_view) { return std::optional(named(1, 1, material).components); };
    data->crafting.push_back({recipes::Recipe::Kind::shapeless, "test:a", 0, 0, {one("minecraft:stick")}, {item("minecraft:stone"), 1}});
    data->late_crafting = 1;
    data->trim_material = [](const ComponentPatch&) { return std::optional<std::string>("minecraft:iron"); };
    return data;
}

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

constexpr BlockPos bench{7, 64, 1}, smithy{8, 64, 1}, chest{9, 64, 1};
ContainerClick click(std::optional<BlockPos> window, std::int16_t slot, std::uint8_t button = 0, std::uint8_t mode = 0) {
    return {user, window, slot, button, mode, false, {8.5, 65, 8.5}, {}};
}
void furnish(Pair& p) {
    p.step({SetGameRule{"randomTickSpeed", 0}});
    if (has_player_rules(p.bundle.rules->id)) p.step({SetGameRule{"doMobSpawning", 0}});
    arrive(p, overworld);
    p.step({place(bench, registry_block("minecraft:crafting_table")), place(smithy, registry_block("minecraft:smithing_table")), place(chest, blocks::chest())});
}

CIRCUIT_TEST("only the current rules changed what the menus do with the packs") {
    const auto pumpkin = item("minecraft:pumpkin"), sugar = item("minecraft:sugar");
    Changes changes;
    for (const auto rules : {first_rules, identity_rules, player_rules, portal_rules}) {
        const bool now = rules == portal_rules;
        Pair p(rules, nullptr, workshop());
        furnish(p);
        std::uint64_t seen{};
        WorldDump state;
        const auto step = [&](std::vector<CommandBody> input) {
            state = p.step(std::move(input));
            seen = seen * 31 + digest(state);
        };
        const auto tell = [&](bool as_now, std::string_view what) {
            if (now && !as_now) changes.text += std::format(" the current rules: {};", what);
        };
        const auto self = [&]() -> const PlayerInventory& { return state.players.at(0); };
        // The table's grid makes something, the recipe is forgotten, and the other grid changes.
        step({SetGameRule{"doLimitedCrafting", 1}, KnowRecipes{user, {0}}, SetPlayerSlot{user, 36, {pumpkin, 2}}});
        step({click(bench, 37), click(bench, 1)});
        step({KnowRecipes{user, {0}, false}});
        step({SetPlayerSlot{user, 1, {sugar, 1}}});
        tell(!self().table[0].empty(), "the other grid keeps its result");
        step({SetPlayerSlot{user, 1, {}}, SetGameRule{"doLimitedCrafting", 0}, CloseContainer{user, {8.5, 65, 8.5}, {}}});
        // A recipe that older builds did not know.
        step({SetPlayerSlot{user, 1, {item("minecraft:stick"), 1}}});
        tell(!self().slots[0].empty(), "the later recipe is made");
        step({SetPlayerSlot{user, 1, {}}, SetPlayerSlot{user, 40, {item("minecraft:stick"), 1}}});
        if (now) step({PlaceRecipe{user, std::nullopt, 0, 2}});
        step({SetPlayerSlot{user, 1, {}}, SetPlayerSlot{user, 40, {}}});
        // What lies in the grid comes back beside the slot that the request names first.
        if (!now) step({SetPlayerSlot{user, 20, {sugar, 3}}, SetPlayerSlot{user, 37, {sugar, 3}}, SetPlayerSlot{user, 1, {sugar, 1}},
                        PlaceRecipe{user, std::nullopt, 0, 0, false, 20}});
        step({SetPlayerSlot{user, 20, {}}, SetPlayerSlot{user, 37, {}}, SetPlayerSlot{user, 1, {}}, SetPlayerSlot{user, 3, {}}});
        // A material that the stack itself names.
        step({SetPlayerSlot{user, 36, {pumpkin, 1}}, SetPlayerSlot{user, 37, {item("minecraft:iron_boots"), 1}}, SetPlayerSlot{user, 38, {sugar, 1}}});
        step({click(smithy, 31, 0, 1), click(smithy, 32, 0, 1), click(smithy, 33, 0, 1)});
        tell(!self().smith[3].empty(), "the stack names the material");
        step({CloseContainer{user, {8.5, 65, 8.5}, {}}});
        // A drag from the chest meets the small window on its way.
        step({SetPlayerSlot{user, 9, {sugar, 9}}, click(chest, 27), click(chest, -999, 0, 5), click(chest, 50, 1, 5)});
        step({click(std::nullopt, 9, 1, 5)});
        tell(!self().drag_stage, "a drag ends in another window");
        step({click(chest, 51, 1, 5), click(chest, -999, 2, 5)});
        if (now) {
            step({click(chest, -999, 0, 5), click(chest, 50, 1, 5)});
            step({PlayerUse{.player = user, .slot = 36, .pos = chest, .survival = true, .reach = 3}});
            tell(!self().drag_stage, "a drag ends as a window opens");
        }
        changes.compare(rules, seen, &Pinned::menus);
    }
    changes.done();
}

CIRCUIT_TEST("only the current rules drop a preview that no packs explain") {
    Changes changes;
    for (const auto rules : {first_rules, identity_rules, player_rules, portal_rules}) {
        Pair p(rules, nullptr, nullptr);
        furnish(p);
        std::uint64_t seen{};
        for (const auto& input : std::initializer_list<CommandBody>{SetPlayerSlot{user, 0, {item("minecraft:stick"), 3}}, SetPlayerSlot{user, 1, {item("minecraft:sugar"), 2}},
                                                                    click(std::nullopt, 1), click(std::nullopt, 9), click(std::nullopt, 0), click(std::nullopt, 10)}) {
            const auto state = p.step({input});
            seen = seen * 31 + digest(state);
            if (rules == portal_rules && circuit::contracts::holds_alternative<ContainerClick>(input))
                require(state.players.at(0).slots[0].empty() && state.players.at(0).slots[10].empty(), "the preview is gone");
        }
        changes.compare(rules, seen, &Pinned::bare);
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

// Found by tools/older_rules.py: each of these had reached the older rule sets, too.
CIRCUIT_TEST("the older rule sets go without what campfires, rims and shelves do now") {
    constexpr BlockPos rim{3, 64, 3}, shelf{5, 64, 3}, embers{8, 64, 2};
    for (const auto rules : {first_rules, identity_rules, player_rules, portal_rules}) {
        const bool now = rules == portal_rules;
        Pair p(rules);
        p.step({SetGameRule{"randomTickSpeed", 0}});
        if (has_player_rules(p.bundle.rules->id)) p.step({SetGameRule{"doMobSpawning", 0}});
        arrive(p, overworld);
        p.step({place(rim, blocks::hopper(Direction::north)), place(rim.relative(Direction::up), blocks::pressure_plate(blocks::ButtonKind::stone)),
                place(shelf, blocks::chiseled_bookshelf(Direction::north)), InsertItem{shelf, 0, {item("minecraft:book"), 1}}});
        auto state = p.step({place(rim, blocks::hopper(Direction::south))});
        require(state_at(state, rim.relative(Direction::up)).is_air() == !now, "a plate stands on a rim");
        state = p.step({PlayerUse{.player = user, .slot = 36, .pos = shelf, .face = Direction::north, .survival = true, .reach = 3, .cursor_x = .9f, .cursor_y = .9f, .cursor_z = 0}});
        require(state.players.at(0).slots[36] == ItemStack{item("minecraft:book"), 1}, "the book comes out");
        if (!has_player_rules(p.bundle.rules->id)) continue;
        p.step({place(embers, registry_block("minecraft:campfire", {{"lit", "true"}}))});
        state = p.step({PlayerMove{user, {8.5, 64.4, 2.5}, 0, 0, true, false}});
        for (int i = 0; i < 3; ++i) state = p.step();
        require((state.players.at(0).avatar->living.health < 20) == now, "a campfire burns who stands in it");
    }
}

// Carts that crowd into each other. Each push adds a fifth of both speeds, so
// that a row of them passes the speed that a world can hold, here at once.
constexpr int row = 12;
WorldDump crowd(Pair& p) {
    p.step({SetGameRule{"randomTickSpeed", 0}});
    if (has_player_rules(p.bundle.rules->id)) p.step({SetGameRule{"doMobSpawning", 0}});
    p.step({ticket(1, {}, 2)});
    std::vector<CommandBody> carts;
    for (int n = 0; n < row; ++n) carts.push_back(SummonEntity{"minecraft:minecart", {4.5 + .05 * n, 90, 4.5}, {60, 0, 0}});
    return p.step(std::move(carts));
}
double fastest(const WorldDump& state) {
    double most = 0;
    for (const auto& e : state.overworld().entities) most = std::max(most, std::abs(e.velocity.x));
    return most;
}

CIRCUIT_TEST("a world of the older rule sets with carts beyond the speed limit opens and goes on") {
    for (const auto rules : {first_rules, identity_rules, player_rules}) {
        Pair p(rules);
        auto state = crowd(p);
        for (int n = 0; n < 40 && fastest(state) <= 64; ++n) state = p.step();
        require(fastest(state) > 64, "the carts are too fast");
        const auto file = circuit::storage::encode_checkpoint({"java-1.21.8", std::string(p.bundle.rules->id), 0, state, {}});
        const auto back = circuit::storage::decode_checkpoint(file);
        require(back && back->state == state, back ? "the file keeps the speeds" : back.error());
        Pair again(rules, &back->state);
        for (int n = 0; n < 20; ++n) require(again.step() == p.step(), std::format("{}: tick {} after the start", rules, n + 1));
    }
}

CIRCUIT_TEST("no other world opens beyond the speed limit") {
    Pair p(player_rules);
    p.step({ticket(1, {}, 2)});
    const auto good = p.step({SummonEntity{"minecraft:minecart", {4.5, 90, 4.5}, {}}});
    const auto refused = [](const WorldDump& state, std::string_view rules) {
        int count = 0;
        for (const auto& factory : {circuit::runtime::strict_engine_factory(), circuit::oracle::oracle_engine_factory()})
            try {
                circuit::runtime::EngineOptions options;
                options.data = packs();
                (void)factory(rules_of(rules), 7, options, &state);
            } catch (const std::exception&) { ++count; }
        return count;
    };
    const auto with = [&](auto change) {
        auto state = good;
        change(state.level(overworld).entities.at(0));
        return state;
    };
    const auto fast = with([](Entity& e) { e.velocity.x = 70; });
    require(refused(fast, player_rules) == 0, "a cart before v15 may be fast");
    require(refused(good, portal_rules) == 0 && refused(fast, portal_rules) == 2, "not under v15");
    for (const double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), 1e200})
        require(refused(with([&](Entity& e) { e.velocity.z = bad; }), player_rules) == 2, std::format("not at {}", bad));
    require(refused(with([](Entity& e) { e.velocity.y = 70; }), player_rules) == 2, "nor straight up");
    Pair other(player_rules);
    other.step({ticket(1, {}, 2)});
    auto snow = other.step({SummonEntity{"minecraft:snowball", {4.5, 90, 4.5}, {}}});
    snow.level(overworld).entities.at(0).velocity.x = 70;
    require(refused(snow, player_rules) == 2, "nor anything but a cart");
}

// The released program never returned from this click, so the process ends
// instead of the whole run waiting for it.
CIRCUIT_TEST("throwing all of a preview without packs comes to an end") {
    for (const auto rules : {first_rules, identity_rules, player_rules, portal_rules}) {
        Pair p(rules, nullptr, nullptr);
        furnish(p);
        p.step({SetPlayerSlot{user, 0, {item("minecraft:stick"), 3}}, SetPlayerSlot{user, 1, {item("minecraft:sugar"), 2}}});
        std::mutex lock;
        std::condition_variable_any done;
        std::jthread guard([&](std::stop_token stop) {
            std::unique_lock held(lock);
            if (done.wait_for(held, stop, std::chrono::seconds(60), [&] { return stop.stop_requested(); }) || stop.stop_requested()) return;
            std::fputs("FAIL throwing all of a preview without packs did not end within a minute\n", stderr);
            std::_Exit(1);
        });
        const auto state = p.step({click(std::nullopt, 0, 1, 4)});
        guard.request_stop();
        require(state.players.at(0).slots[0].empty() && state.overworld().entities.empty(), "the preview is gone and nothing lies there");
    }
}
} // namespace
