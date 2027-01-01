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
        m.step({Machine::order(ScheduleFunction{"p:due", false, 1, false})});
        const auto from = take(m.strict->dump()).size();
        seen = take(m.step({m.run("function p:typed")}));
        require(std::vector(seen.begin() + std::ptrdiff_t(from), seen.end()) ==
                std::vector<std::string>{"typed", "first", "second", "due"}, "the order of one tick");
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
        require(!m.options.block_interpreter.on_tick && !m.options.block_interpreter.on_load, "empty tags count as none");
        require(take(m.step({LevelsStarted{}})).empty() && m.strict->scheduled_functions().empty(), "nothing ran");
    }
}
} // namespace
