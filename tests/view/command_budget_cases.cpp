// SPDX-License-Identifier: AGPL-3.0-only
// The work that functions, schedules and searches of one tick may cause.
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/block_interpreter.hpp"
#include "../../src/server/entity_data.hpp"
#include "../../src/server/command_data.hpp"
#include "../../src/server/server_data.hpp"
#include "../../src/server/storage_edit.hpp"
#include <circuit/runtime/strict.hpp>
#include <circuit/gameplay/function_schedule.hpp>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <ranges>

namespace {
using namespace circuit::test;
namespace fs = std::filesystem;
namespace rt = circuit::runtime;
namespace host = circuit::server;
constexpr auto versions = std::array{"java-1.21.4", "java-1.21.8"};
constexpr PlayerKey alice{62, 11};

struct Pack {
    fs::path root;
    Pack() {
        auto path = (fs::temp_directory_path() / "circuit-budget-XXXXXX").string();
        require(::mkdtemp(path.data()) != nullptr, "a directory for the pack");
        root = path;
        write("pack.mcmeta", R"({"pack":{"pack_format":61,"supported_formats":[61,81]}})");
    }
    ~Pack() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    void write(const fs::path& file, std::string_view text) const {
        fs::create_directories((root / file).parent_path());
        std::ofstream(root / file, std::ios::binary) << text;
    }
    void add(std::string_view name, std::string_view body) const {
        write(std::format("data/p/function/{}.mcfunction", name), body);
    }
};

std::string repeat(std::size_t n, std::string_view line) {
    std::string out;
    while (n--) (out += line) += '\n';
    return out;
}

// {v:"xxx..."} as a network tag.
StorageValue document(std::size_t length) {
    std::string text{'\x0a', '\x08', '\0', '\x01', 'v', char(length >> 8), char(length & 255)};
    text.append(length, 'x').push_back('\0');
    return StorageValue::read(std::as_bytes(std::span(text))).value();
}

struct Machine {
    const VersionBundle& bundle;
    host::ServerData data;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    double spent{}; // milliseconds of the last tick

    Machine(std::string_view id, const Pack& pack)
        : bundle(**BundleRegistry::select_for_replay(id, portal_rules)),
          data(host::load_server_data(bundle, {{}, {pack.root}}).value()) {
        options.block_interpreter = host::command_interpreter(data);
        options.load_entity = host::entity_loader(data);
        options.store_number = host::storage_edit::assign;
        WorldDump initial;
        initial.entity_namespace = circuit::entity::Uuid{27, 51};
        initial.next_entity_id = 1;
        restore(initial);
        step({ticket(12, {}, 1), SetGameRule{"randomTickSpeed", 0}, SetGameRule{"doMobSpawning", 0}, SetCommandBlocks{true},
              PlayerPresence{alice, {8.5, 64., 8.5}}});
        step();
    }
    static CommandBody order(WorldOperation op) {
        StoredPlacement body;
        body.return_only = true;
        body.operation = std::move(op);
        return body;
    }
    void restore(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 0, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 0, options, &state);
    }
    WorldDump step(std::vector<CommandBody> input = {}, DimensionId level = DimensionId::overworld) {
        auto commands = admit(std::move(input));
        for (auto& command : commands) command.dimension = level;
        const auto from = std::chrono::steady_clock::now();
        strict->advance(commands);
        spent = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
        oracle->advance(commands);
        auto state = strict->dump();
        require(state == oracle->dump() && strict->trace() == oracle->trace() && strict->block_effects() == oracle->block_effects() &&
                strict->events() == oracle->events(), "both engines agree");
        return state;
    }
    CommandBody run(std::string_view text) const { return order(RunCommand{std::string(text), alice}); }
};

int score(const WorldDump& state, std::string_view holder) {
    const auto board = circuit::gameplay::Scoreboard::restore(state.scores.image()).value();
    const auto& all = board.objectives().at("o").scores;
    const auto it = all.find(holder);
    return it == all.end() ? 0 : it->second;
}

// The refusals that alice reads.
std::ptrdiff_t refusals(const rt::Engine& engine) {
    return std::ranges::count_if(engine.block_effects().messages, [](const rt::BlockMessage& m) {
        const std::string_view text(reinterpret_cast<const char*>(m.packet.data()), m.packet.size());
        return m.audience == std::vector{alice} && text.contains("Too many function commands in this tick. The rest did not run.");
    });
}

CIRCUIT_TEST("the functions of a tick share one budget, and schedules beyond it run in the next tick") {
    Pack pack;
    pack.add("line", repeat(100, "scoreboard players add a o 1"));
    pack.add("big", repeat(40, "function p:line")); // 4041 lines with the call
    pack.add("one", "scoreboard players add b o 1");
    for (int i = 0; i < 20; ++i) pack.add(std::format("s{:02}", i), "function p:big");
    for (const auto version : versions) {
        Machine m(version, pack);
        m.step({ScoreMutation{ScoreMutation::Create{"o", {}}}});
        std::vector<CommandBody> batch;
        for (int i = 0; i < 20; ++i) batch.push_back(Machine::order(ScheduleFunction{std::format("p:s{:02}", i), false, 1, false}));
        auto state = m.step(batch);
        const auto first = score(state, "a");
        // Sixteen whole functions and a part of the seventeenth.
        require(first > 16 * 4000 && first < 17 * 4000, std::format("the first tick runs its budget, not {} lines", first));
        require(m.strict->scheduled_functions().size() == 3, "three functions wait");
        m.restore(state);
        state = m.step();
        require(score(state, "a") == first + 3 * 4000, "they run in the next tick, also after a restart");
        require(m.strict->scheduled_functions().empty(), "nothing waits any longer");

        std::vector<CommandBody> typed(18, m.run("function p:big"));
        typed.push_back(m.run("function p:one"));
        typed.push_back(m.run("scoreboard players add c o 1"));
        const auto before = score(state, "a");
        state = m.step(typed);
        const auto ran = score(state, "a") - before;
        require(ran > 16 * 4000 && ran < 17 * 4000, std::format("typed functions share the budget, not {} lines", ran));
        require(refusals(*m.strict) == 3, "the function that was cut and the two after it say so");
        require(score(state, "b") == 0 && score(state, "c") == 1, "other commands still run");
        state = m.step({m.run("function p:one")});
        require(score(state, "b") == 1 && !refusals(*m.strict), "the next tick has a new budget");
    }
}

CIRCUIT_TEST("reading large storage in a function counts against the budget of the tick") {
    Pack pack;
    pack.add("read", repeat(1500, "scoreboard players add a o 1\nexecute if data storage p:big v"));
    pack.add("few", repeat(1000, "scoreboard players add b o 1\nexecute if data storage p:small v"));
    Machine m(versions[1], pack);
    m.step({ScoreMutation{ScoreMutation::Create{"o", {}}}});
    auto state = m.strict->dump();
    state.command_storage = circuit::gameplay::StorageSnapshot({{"p:big", document(60000)}, {"p:small", document(10)}});
    m.restore(state);
    state = m.step({m.run("function p:few")});
    require(score(state, "b") == 1000 && !refusals(*m.strict), "small values cost nothing");
    state = m.step({m.run("function p:read")});
    const auto read = score(state, "a");
    // A line, its counter and 58 for the text.
    require(read > 1000 && read < 1100, std::format("the budget ends the function, not after {} reads", read));
    require(refusals(*m.strict) == 1, "with a message");
}

CIRCUIT_TEST("a function writes storage beside a full store") {
    Pack pack;
    pack.add("store", repeat(1000, "data modify storage p:x a set value 1"));
    pack.add("filter", repeat(1000, "fill 0 80 0 0 80 0 stone replace dirt"));
    Machine m(versions[1], pack);
    auto state = m.strict->dump();
    auto documents = state.command_storage.image();
    for (int i = 0; i < 4096 - 8; ++i) documents.push_back({std::format("p:a{:04}", i), document(1800)});
    documents.push_back({"p:x", document(1)});
    state.command_storage = circuit::gameplay::StorageSnapshot(documents);
    m.step({m.run("function p:store")});
    m.step({m.run("function p:filter")});
    m.restore(state);
    state = m.step({m.run("function p:store")});
    const auto after = state.command_storage.image();
    require(after.size() == documents.size() && std::ranges::equal(after | std::views::take(4088), documents | std::views::take(4088)),
            "the other values stay");
    require(after.back().id == "p:x" && !(after.back() == documents.back()), "the function wrote its value");
}

CIRCUIT_TEST("the searches of spreadplayers share one budget of work per tick") {
    Pack pack;
    pack.add("line", "say x");
    Machine m(versions[1], pack);
    using circuit::contracts::FillBlocks;
    auto state = m.step({Machine::order(FillBlocks{{0, 60, 0}, {15, 60, 15}, circuit::gameplay::blocks::stone().raw()})});
    std::vector<BoundActor> all;
    for (int i = 0; i < 4096; ++i) {
        Entity e{EntityKind::item};
        e.id = {state.next_entity_id++};
        e.uuid = {5, e.id.value};
        e.position = {8.5, 70., 8.5};
        e.seeded = true;
        e.item().stack = {circuit::gameplay::items::coal, 1};
        e.item().pickup_delay = 32767;
        all.push_back({e.id, e.uuid.high, e.uuid.low, DimensionId::overworld});
        state.level(DimensionId::overworld).entities.push_back(e);
    }
    const auto spread = [&](int n, float distance) {
        return Machine::order(SpreadPlayers{8.f, 8.f, distance, 7.f, std::nullopt, false, {all.begin(), all.begin() + n}});
    };
    using circuit::gameplay::OperationFault;
    // The first search either fits, or ends at the limit and leaves nothing
    // for the second one of the same tick.
    for (const auto& [n, d, fits] : {std::tuple{40, 1.f, true}, {4096, 1.f, false}, {4096, 0.f, true}}) {
        m.restore(state);
        m.step({spread(n, d), spread(2, 0.f)});
        const auto updates = m.strict->placement_updates();
        require(updates.size() == 2, "two reports");
        require((updates[0].result.status == PlacementStatus::placed) == fits, std::format("the search of {} at {}", n, d));
        require((updates[1].result.status == PlacementStatus::placed) == fits, std::format("the search after {} at {}", n, d));
        if (fits) continue;
        require(updates[0].result.operation && updates[0].result.operation->fault == static_cast<std::uint8_t>(OperationFault::spread_failed),
                "the first search ends without a place");
        require(updates[1].result.status == PlacementStatus::capacity, "the second search has no budget left");
    }
}

// The fixtures compare one engine with the official servers. Here both
// engines compare the same states.
CIRCUIT_TEST("both engines summon data, fill slots and move parties to another dimension alike") {
    for (const auto version : versions) {
        Pack pack;
        pack.add("line", "say x");
        Machine m(version, pack);
        const auto all = [&](std::initializer_list<std::string_view> lines) {
            for (const auto line : lines) {
                m.step({m.run(line)});
                m.step();
            }
            for (int i = 0; i < 5; ++i) m.step();
            return m.step();
        };
        all({"difficulty hard"});
        m.step({ticket(13, {}, 1)}, DimensionId::the_nether);
        for (int i = 0; i < 5; ++i) m.step();
        auto state = all({"summon pig 8.5 70 8.5 {Tags:[a],NoGravity:1b,Age:-100}",
                          "summon oak_boat 5.5 70 5.5 {Tags:[a],NoGravity:1b,Passengers:[{id:'minecraft:cow'},{id:'minecraft:pig'}]}",
                          "summon chest_minecart 3.5 70 3.5 {Tags:[a,c],Items:[{Slot:1b,id:'minecraft:dirt',count:5}]}",
                          "summon zombie 10.5 70 10.5 {Tags:[a,z],NoAI:1b,NoGravity:1b}",
                          "summon item 12.5 70 12.5 {Tags:[a],NoGravity:1b,Item:{id:'minecraft:dirt',count:3}}",
                          "item replace entity @e[tag=c] container.0 with stone 3", "item replace entity @e[tag=z] weapon with iron_sword"});
        const auto count = [&](DimensionId level) { return state.level(level).entities.size(); };
        require(count(DimensionId::overworld) == 7 && count(DimensionId::the_nether) == 0, std::format("{}: seven bodies appear", version));
        state = all({"execute in minecraft:the_nether run setblock 4 70 4 stone",
                     "execute in minecraft:the_nether if block 4 70 4 stone run tp @e[tag=a] 8 70 8"});
        require(count(DimensionId::overworld) == 0 && count(DimensionId::the_nether) == 7, std::format("{}: all seven leave, not {} with {} left", version, count(DimensionId::the_nether),
                                                                                                        count(DimensionId::overworld)));
        const auto& there = state.level(DimensionId::the_nether).entities;
        require(std::ranges::any_of(there, [](const Entity& e) {
            return e.kind == EntityKind::minecart && e.minecart().load && e.minecart().load->slots.at(0).count == 3 &&
                e.minecart().load->slots.at(1).count == 5;
        }), "the cart keeps its load");
        require(std::ranges::any_of(there, [](const Entity& e) {
            return e.kind == EntityKind::boat && std::ranges::count_if(e.vehicle_ride().read().seats, [](const auto& s) { return s.creature.value != 0; }) == 2;
        }), "the boat keeps its passengers");
        m.restore(state);
        m.step();
        state = all({"execute in minecraft:overworld run tp @e[tag=a,type=!pig] 8 70 8"});
        require(count(DimensionId::overworld) == 6, std::format("{}: they come back after a restart", version));
    }
}
} // namespace
