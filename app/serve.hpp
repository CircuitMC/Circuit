// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "config.hpp"
#include <stdexcept>
#include <string>
#include <utility>

namespace circuit::app {
class PropertiesFile;

// The simulation threw inside a tick. The input is in the log and the world
// is closed. With restart set, a fresh start of the program recovers it.
struct SimulationFault : std::runtime_error {
    SimulationFault(const std::string& what, bool again, std::string input = {})
        : std::runtime_error(what), restart(again), console(std::move(input)) {}
    bool restart{};
    std::string console; // input that was read, but not yet carried out
};

// With a server.properties the file is rewritten at startup and by the
// commands that change one of its values.
// `console` precedes what the console reads, as after a restart.
void serve(const Config& config, bool read_console, PropertiesFile* properties = nullptr, std::string console = {});
}
