// SPDX-License-Identifier: AGPL-3.0-only
// The work that functions, schedules and searches of one tick may cause.
#include "command_machine.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::test::machine;

// {v:"xxx..."} as a network tag.
StorageValue document(std::size_t length) {
    std::string text{'\x0a', '\x08', '\0', '\x01', 'v', char(length >> 8), char(length & 255)};
    text.append(length, 'x').push_back('\0');
    return StorageValue::read(std::as_bytes(std::span(text))).value();
}

int score(const WorldDump& state, std::string_view holder) {
    const auto board = circuit::gameplay::Scoreboard::restore(state.scores.image()).value();
    const auto& all = board.objectives().at("o").scores;
    const auto it = all.find(holder);
    return it == all.end() ? 0 : it->second;
}

// The refusals that alice reads.
std::ptrdiff_t refusals(const rt::Engine& engine, std::string_view why = "This function did not run.") {
    return std::ranges::count_if(engine.block_effects().messages, [&](const rt::BlockMessage& m) {
        const std::string_view text(reinterpret_cast<const char*>(m.packet.data()), m.packet.size());
        return m.audience == std::vector{alice} && text.contains("Too many function commands in this tick. ") && text.contains(why);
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
        // The seventeenth uses the budget up and still ends.
        require(first == 17 * 4000, std::format("the first tick runs its budget, not {} lines", first));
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
        require(ran == 17 * 4000, std::format("typed functions share the budget, not {} lines", ran));
        require(refusals(*m.strict) == 2, "the two functions after them say so");
        require(score(state, "b") == 0 && score(state, "c") == 1, "other commands still run");
        state = m.step({m.run("function p:one")});
        require(score(state, "b") == 1 && !refusals(*m.strict), "the next tick has a new budget");
    }
}

CIRCUIT_TEST("a function that schedules itself again is never lost to the budget of a tick") {
    Pack pack;
    pack.add("line", repeat(100, "scoreboard players add a o 1"));
    pack.add("big", repeat(40, "function p:line"));
    for (int i = 0; i < 20; ++i) pack.add(std::format("s{:02}", i), std::format("function p:big\nschedule function p:s{:02} 1t", i));
    for (const auto version : versions) {
        Machine m(version, pack);
        m.step({ScoreMutation{ScoreMutation::Create{"o", {}}}});
        std::vector<CommandBody> batch;
        for (int i = 0; i < 20; ++i) batch.push_back(Machine::order(ScheduleFunction{std::format("p:s{:02}", i), false, 1, false}));
        m.step(batch);
        for (int tick = 0; tick < 3; ++tick) {
            require(m.strict->scheduled_functions().size() == 20, std::format("{}: all functions are still planned after tick {}", version, tick));
            m.step();
        }
        m.kept("scheduled functions", 2);
    }
}

CIRCUIT_TEST("functions that call themselves without end stop at the limit, and the world goes on") {
    const std::string more = "scoreboard players add a o 1\n";
    Pack pack;
    pack.add("loop", more + "function p:loop");
    pack.add("ping", more + "function p:pong");
    pack.add("pong", more + "execute if score a o matches 1.. run function p:ping");
    pack.add("twice", more + "function p:twice\nfunction p:twice");
    pack.add("store", more + "execute store result score b o run function p:store\nreturn 1");
    pack.add("return", more + "return run function p:return");
    pack.add("macro", "$scoreboard players add $(x) o 1\nfunction p:macro {x:\"a\"}");
    pack.add("crowd", more + "execute as @e run function p:crowd\nexecute as @e run function p:crowd");
    pack.add("again", more + "function p:again\nschedule function p:again 1t");
    pack.add("one", "scoreboard players add c o 1");
    for (const auto version : versions)
        for (const auto name : {"loop", "ping", "twice", "store", "return", "macro", "crowd"}) {
            Machine m(version, pack);
            auto state = m.step({ScoreMutation{ScoreMutation::Create{"o", {}}}});
            state = m.step({m.run(std::format("function p:{} {}", name, std::string_view(name) == "macro" ? "{x:a}" : ""))});
            const auto typed = score(state, "a");
            require(typed > 10000 && typed <= 65536, std::format("{} {}: {} lines of one call", version, name, typed));
            state = m.step({m.run("function p:one"), Machine::order(ScheduleFunction{std::format("p:{}", name), false, 1, false})});
            require(score(state, "c") == 1, "the next tick runs commands again");
            m.kept(name, 2);
            require(m.spent < 20000, "a tick ends in time");
        }
}

CIRCUIT_TEST("a function calls itself thousands of times and its results arrive") {
    Pack pack;
    pack.add("down", "scoreboard players remove a o 1\nexecute if score a o matches 1.. run function p:down\nscoreboard players add b o 1");
    pack.add("sum", "scoreboard players remove a o 1\nexecute if score a o matches ..0 run return 5\n"
                    "execute store result score c o run function p:sum\nscoreboard players add c o 1\nreturn 7");
    pack.add("deep", "scoreboard players remove a o 1\nexecute if score a o matches 1.. run return run function p:deep\nreturn 9");
    pack.add("again", "return run function p:deep");
    pack.write("data/p/tags/function/both.json", R"({"values":["p:deep","p:again"]})");
    pack.add("call", "execute store result score d o run function #p:both");
    for (const auto version : versions) {
        Machine m(version, pack);
        m.step({ScoreMutation{ScoreMutation::Create{"o", {}}}});
        const auto with = [&](int n, std::string_view call) { return m.step({m.run(std::format("scoreboard players set a o {}", n)), m.run(call)}); };
        auto state = with(9000, "function p:down");
        require(score(state, "a") == 0 && score(state, "b") == 9000, "every call goes on behind the inner one");
        state = with(6000, "function p:sum");
        require(score(state, "a") == 0 && score(state, "c") == 8, "the stored result is that of the inner call");
        state = with(6000, "execute store result score d o run function p:deep");
        require(score(state, "a") == 0 && score(state, "d") == 9, "a returned call passes its result on");
        state = with(50, "function p:call");
        require(score(state, "a") == -1 && score(state, "d") == 18, std::format("a tag adds the results up: {} {}", score(state, "a"), score(state, "d")));
        m.kept("recursion");
    }
}

CIRCUIT_TEST("reading large storage in a function counts against the budget of the tick") {
    Pack pack;
    pack.add("read", repeat(1000, "scoreboard players add a o 1\nexecute if data storage p:big v\n"
                                  "execute if data storage p:big v\nexecute if data storage p:big v"));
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
    // Four lines and three times 58 for the text, from the budget of the tick
    // and that of the last call.
    require(read > 700 && read < 750, std::format("the budget ends the function, not after {} reads", read));
    require(refusals(*m.strict, "The rest did not run.") == 1, "with a message");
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

CIRCUIT_TEST("a selector pays for the saved form of every entity that it reads") {
    Pack pack;
    pack.add("line", repeat(100, "scoreboard players add a o 1"));
    pack.add("big", repeat(40, "function p:line"));
    pack.add("look", repeat(20, "execute if entity @e[type=pig,nbt={Age:7}]"));
    pack.add("one", "scoreboard players add b o 1");
    for (const auto version : versions) {
        Machine m(version, pack);
        m.step({ScoreMutation{ScoreMutation::Create{"o", {}}}});
        m.step({SetGameRule{"maxEntityCramming", 0}});
        for (int i = 0; i < 100; ++i) m.step({m.run("summon pig 8 70 8 {NoAI:1b,NoGravity:1b}")});
        // Sixteen of these leave less than a thousand lines.
        std::vector<CommandBody> typed(16, m.run("function p:big"));
        typed.push_back(m.run("function p:one"));
        require(score(m.step(typed), "b") == 1, "there is work left after the lines alone");
        typed.insert(typed.begin(), m.run("function p:look"));
        const auto after = score(m.step(typed), "b");
        require(after == 1, std::format("two thousand forms use it up, not {}", after));
    }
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
        m.kept("every party");
    }
}
} // namespace
