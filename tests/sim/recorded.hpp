// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/auth/json.hpp>
#include <circuit/gameplay/physics.hpp>
#include <format>
#include <fstream>
#include <functional>
#include <sstream>

// The fixtures that tools/probe/recording_fixture.py writes.
namespace circuit::test::recorded {
using auth::Json;

inline const Json& at(const Json& value, std::string_view key) {
    const auto* found = value.find(key);
    require(found != nullptr, std::string(key));
    return *found;
}

// "stone_slab[type=bottom]": the default state with these properties.
inline BlockState block(std::string_view text) {
    const auto open = text.find('[');
    const auto id = registry::find_block("1.21.8", text.substr(0, open));
    require(id.has_value(), std::string(text));
    auto properties = registry::properties(registry::block(*id).default_state);
    if (open != text.npos) {
        std::istringstream list(std::string(text.substr(open + 1, text.size() - open - 2)));
        for (std::string pair; std::getline(list, pair, ',');) {
            const auto split = pair.find('=');
            bool known = false;
            for (auto& [key, value] : properties)
                if (key == pair.substr(0, split)) value = pair.substr(split + 1), known = true;
            require(known, std::string(text));
        }
    }
    const auto state = registry::state_of(*id, properties).value();
    return gameplay::physics::modeled_state_of(state).value_or(BlockState::registered(state));
}

inline void each(std::string_view probe, std::string_view version, const std::function<void(const std::string&, const Json&)>& read) {
    const auto path = std::format("{}/tests/fixtures/probes/{}-{}.jsonl", CIRCUIT_SOURCE_DIR, probe, version);
    std::ifstream file(path);
    require(bool(file), path);
    std::string line;
    for (std::getline(file, line); std::getline(file, line);) {
        const auto row = Json::parse(line).value();
        read(at(row, "case").as_string(), at(row, "value"));
    }
}

} // namespace circuit::test::recorded
