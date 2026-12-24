// SPDX-License-Identifier: AGPL-3.0-only
// Which replies other operators read, against recordings of official servers
// (tests/fixtures/commands/echo-*.txt).
#include "../../src/view/command_echo.hpp"
#include "../support/check.hpp"
#include <fstream>

namespace {
using circuit::test::require;

CIRCUIT_TEST("other operators read the replies official servers broadcast") {
    for (const auto* version : {"1.21.4", "1.21.8"}) {
        std::ifstream file(std::string(CIRCUIT_SOURCE_DIR) + "/tests/fixtures/commands/echo-" + version + ".txt");
        require(bool(file), "missing fixture");
        std::size_t rows{};
        for (std::string line; std::getline(file, line);) {
            if (!line.starts_with("+ ") && !line.starts_with("- ")) continue;
            ++rows;
            require(circuit::view::broadcast_reply(line.substr(2)) == (line[0] == '+'), std::string(version) + " " + line);
        }
        require(rows > 130, "fixture too short");
    }
}
} // namespace
