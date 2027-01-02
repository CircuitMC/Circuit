// SPDX-License-Identifier: AGPL-3.0-only
// The functions of #minecraft:load and #minecraft:tick, next to those that /schedule made due.
// The order follows commands/tick_tags, recorded on both official servers.
#include "command_machine.hpp"

namespace {
using namespace circuit::test;
using namespace circuit::test::machine;

// Each run appends its name to a list in the storage.
std::string row(std::string_view who) { return std::format("data modify storage p:log e append value \"{}\"\n", who); }

std::vector<std::string> take(const WorldDump& state) {
    std::vector<std::string> names;
    for (const auto& entry : state.command_storage.image()) {
        if (entry.id != "p:log") continue;
        const auto bytes = entry.value.bytes();
        const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        for (std::size_t at = 0; at < text.size();) {
            auto best = std::string_view::npos;
            std::string_view found;
            for (const std::string_view name : {"load", "first", "second", "due", "typed"})
                if (const auto next = text.find(name, at); next < best) best = next, found = name;
            if (best == std::string_view::npos) break;
            names.emplace_back(found);
            at = best + found.size();
        }
    }
    return names;
}

void tag(const Pack& pack, std::string_view name, std::string_view members) {
    pack.write(std::format("data/minecraft/tags/function/{}.json", name), std::format(R"({{"values":[{}]}})", members));
}

Pack rows() {
    Pack pack;
    for (const std::string_view name : {"load", "first", "second", "due", "typed"}) pack.add(name, row(name));
    return pack;
}

CIRCUIT_TEST("the tick functions run in every tick, after typed commands and before scheduled functions") {
    const Pack pack = rows();
    tag(pack, "tick", R"("p:first","p:second")");
    for (const auto version : versions) {
        Machine m(version, pack);
        const auto before = take(m.strict->dump()).size();
        m.step();
        auto seen = take(m.step());
        require(seen.size() == before + 4, "both functions run once in each tick");
        m.step({Machine::order(ScheduleFunction{"p:due", false, 2, false})});
        const auto from = take(m.strict->dump()).size();
        seen = take(m.step({m.run("function p:typed")}));
        std::string order;
        for (auto i = from; i < seen.size(); ++i) order += seen[i] + " ";
        require(order == "typed first second due ", "the order of one tick: " + order);
        m.kept("tick functions", 3);
    }
}

CIRCUIT_TEST("the load functions run once when the levels start, before the tick functions") {
    const Pack pack = rows();
    tag(pack, "load", R"("p:load")");
    tag(pack, "tick", R"("p:first")");
    for (const auto version : versions) {
        Machine m(version, pack);
        const auto from = take(m.strict->dump()).size();
        auto seen = take(m.step({LevelsStarted{}}));
        require(std::vector(seen.begin() + std::ptrdiff_t(from), seen.end()) == std::vector<std::string>{"load", "first"},
                "load comes first");
        require(m.strict->scheduled_functions().empty(), "nothing stays in the schedule");
        seen = take(m.step());
        require(seen.back() == "first" && std::ranges::count(seen, "load") == 1, "and only once");
    }
}

CIRCUIT_TEST("without the two tags a tick and a start leave no work") {
    const Pack pack = rows();
    tag(pack, "tick", "");
    for (const auto version : versions) {
        Machine m(version, pack);
        require(m.options.block_interpreter.on_tick.empty() && m.options.block_interpreter.on_load.empty(), "empty tags count as none");
        require(take(m.step({LevelsStarted{}})).empty() && m.strict->scheduled_functions().empty(), "nothing ran");
    }
}

CIRCUIT_TEST("a tick function sees the clock before its step, and a delay counts from there") {
    const Pack pack = rows();
    pack.add("clock", "execute store result score #t o run time query gametime\nschedule function p:due 1t\n");
    tag(pack, "tick", R"("p:clock")");
    for (const auto version : versions) {
        Machine m(version, pack);
        m.step({ScoreMutation{ScoreMutation::Create{"o", {}}}});
        const auto before = take(m.strict->dump()).size();
        const auto state = m.step();
        const auto board = circuit::gameplay::Scoreboard::restore(state.scores.image()).value();
        require(board.objectives().at("o").scores.at("#t") == int(state.time) - 1, "the time of the last tick");
        require(take(state).size() == before + 1 && m.strict->scheduled_functions().empty(), "one tick later is this tick");
    }
}

CIRCUIT_TEST("each tick function has its own chain limit, and a broken member silences the tag") {
    const Pack pack = rows();
    pack.add("long", repeat(30, "data modify storage p:log e append value \"due\""));
    tag(pack, "tick", R"("p:first","p:long","p:second","p:first")");
    for (const auto version : versions) {
        Machine m(version, pack);
        m.step({SetGameRule{"maxCommandChainLength", 10}});
        const auto before = std::ptrdiff_t(take(m.strict->dump()).size());
        const auto seen = take(m.step());
        const std::vector now(seen.begin() + before, seen.end());
        require(now.front() == "first" && now.back() == "second" && now.size() == 11 && std::ranges::count(now, "due") == 9,
                std::format("nine lines of the long one and all of the others, {} in all", now.size()));
    }
    for (const std::string_view broken : {"p:none", "p:error"}) {
        const Pack other = rows();
        other.add("error", "no such command\n");
        tag(other, "tick", std::format(R"("p:first","{}")", broken));
        for (const auto version : versions) {
            Machine m(version, other);
            require(m.options.block_interpreter.on_tick.empty() && take(m.step()).empty(), broken);
        }
    }
    // One that is optional is left out alone (the case "optional function").
    const Pack third = rows();
    third.add("error", "no such command\n");
    tag(third, "tick", R"({"id":"p:error","required":false},"p:first",{"id":"p:none","required":false})");
    for (const auto version : versions) {
        Machine m(version, third);
        const auto before = std::ptrdiff_t(take(m.strict->dump()).size());
        const auto seen = take(m.step());
        require(std::vector(seen.begin() + before, seen.end()) == std::vector<std::string>{"first"}, "the member without an error runs");
    }
}

CIRCUIT_TEST("a tick function may ask the predicates of a pack") {
    const Pack pack = rows();
    pack.write("data/p/predicate/dry.json", R"({"condition":"minecraft:weather_check","raining":false})");
    pack.write("data/p/predicate/wet.json", R"({"condition":"minecraft:weather_check","raining":true})");
    pack.add("ask", "execute if predicate p:dry run function p:first\nexecute if predicate p:wet run function p:second");
    tag(pack, "tick", R"("p:ask")");
    for (const auto version : versions) {
        Machine m(version, pack);
        const auto before = std::ptrdiff_t(take(m.strict->dump()).size());
        const auto seen = take(m.step());
        require(std::vector(seen.begin() + before, seen.end()) == std::vector<std::string>{"first"}, "the weather of the running tick");
    }
}
} // namespace
