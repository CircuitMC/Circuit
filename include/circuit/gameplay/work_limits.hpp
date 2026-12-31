// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/commands.hpp>
#include <circuit/contracts/version.hpp>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

namespace circuit::gameplay {

// Circuit capacities, separate from the versions' argument ranges in
// game_rule_range. Even an unpowered loop of chain blocks walks every link.
constexpr std::int32_t rule_work_limit(std::string_view name) noexcept {
    if (name == "randomTickSpeed") return 1'000'000;
    if (name == "maxCommandChainLength") return 65'536;
    return INT32_MAX;
}

// Old checkpoints may predate these capacities. Keep all other values
// for ordinary validation, including any that were never legal.
inline auto limited_game_rules(const contracts::VersionBundle& bundle, std::map<std::string, std::int32_t> rules) {
    for (auto it = rules.begin(); it != rules.end();) {
        const auto limit = rule_work_limit(it->first);
        if (it->second > limit) {
            it->second = limit;
            if (const auto* rule = bundle.schema.game_rule(it->first); rule && rule->default_value == limit) {
                it = rules.erase(it);
                continue;
            }
        }
        ++it;
    }
    return rules;
}

// A negative chain used to remove the limit altogether.
constexpr contracts::HostRules limited_updates(contracts::HostRules rules) noexcept {
    if (rules.chain < 0 || rules.chain > contracts::HostRules::default_chain)
        rules.chain = contracts::HostRules::default_chain;
    return rules;
}

} // namespace circuit::gameplay
