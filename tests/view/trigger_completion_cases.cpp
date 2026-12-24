// SPDX-License-Identifier: AGPL-3.0-only
#include "command_exchange.hpp"

namespace circuit::test {
CIRCUIT_TEST("a player without permissions is offered the triggers that are enabled for them") {
    for (const bool modern : {false, true}) {
        exchange::Server s(modern ? "java-1.21.8" : "java-1.21.4", {}, exchange::ranks());
        s.other("bob");
        for (const auto* line : {"scoreboard objectives add vote trigger", "scoreboard objectives add shut trigger",
                                 "scoreboard objectives add kills dummy", "scoreboard players enable bob vote"})
            s.command(line);
        const auto names = [&](std::string_view text) {
            std::string out;
            for (const auto& match : s.suggestions(text, "bob").matches) out += match.text + " ";
            return out;
        };
        require(names("/trigger ") == "vote ", "objectives: " + names("/trigger "));
        require(names("/trigger vote ") == "add set ", "forms: " + names("/trigger vote "));
        require(names("/tri") == "trigger ", "the command: " + names("/tri"));
    }
}
} // namespace circuit::test
