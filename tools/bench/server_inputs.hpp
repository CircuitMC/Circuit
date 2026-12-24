// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/version.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/runtime/engine.hpp>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

namespace circuit::bench {

// A world under the current rules, its clients, and what they do. All of it
// follows from the name, the version and the tick.
struct ServerInput {
    std::uint64_t seed{7};
    runtime::EngineOptions options;
    gameplay::WorldDump world;
    std::vector<contracts::Vec3> clients; // where each one joins
    std::size_t late{};                   // so many of the last ones join in the first measured tick
    std::uint8_t view{10}, simulation{8}, game_mode{};
    int warmup{400}, ticks{1000};
    // What the operator admits before the tick after `time`, to build the scene.
    std::function<std::vector<contracts::CommandBody>(contracts::Tick time)> commands = [](auto) {
        return std::vector<contracts::CommandBody>{};
    };
    // The position a client reports before a turn. Turns count from the first
    // measured tick and are negative before it.
    std::function<std::optional<contracts::Vec3>(std::size_t client, int turn)> move = [](auto, auto) {
        return std::optional<contracts::Vec3>{};
    };
};

// Throws for an unknown name. `view` replaces the view distance; the
// simulation distance is the same, up to the limit of the rules.
ServerInput server_input(std::string_view name, const contracts::VersionBundle& bundle, std::optional<int> view = {});

} // namespace circuit::bench
