// SPDX-License-Identifier: AGPL-3.0-only
#include "fixture_commands.hpp"
#include "scheduled_summon.hpp"
#include "wire.hpp"
#include <map>
#include <memory>

namespace circuit::server {
evidence::CommandReader fixture_commands() {
    auto wires = std::make_shared<std::map<std::int32_t, Wire>>();
    return [wires](const contracts::VersionBundle& bundle, std::string_view command) -> std::vector<contracts::CommandBody> {
        const auto& wire = wires->try_emplace(bundle.protocol, bundle.protocol).first->second;
        // Fixtures give absolute coordinates, so the source position is never read.
        const auto summon = prepare_summon(bundle, wire, command, contracts::DimensionId::overworld, {});
        if (!summon.body) return {};
        return {*summon.body};
    };
}
} // namespace circuit::server
