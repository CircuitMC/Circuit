// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "config.hpp"
#include <stdexcept>
#include <string>

namespace circuit::app {
class PropertiesFile;

// The simulation threw inside a tick. The input is in the log and the world
// is closed. With restart set, a fresh start of the program recovers it.
struct SimulationFault : std::runtime_error {
    SimulationFault(const std::string& what, bool again) : std::runtime_error(what), restart(again) {}
    bool restart{};
};

// With a server.properties the file is rewritten at startup and by the
// commands that change one of its values.
void serve(const Config& config, bool read_console, PropertiesFile* properties = nullptr);
}
