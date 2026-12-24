// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/protocol/statistics.hpp>
#include <algorithm>

namespace circuit::protocol {

std::optional<std::int32_t> statistic_id(const ContentTables& tables, contracts::StatisticKind kind,
                                         std::string_view name) {
    if (!name.starts_with("minecraft:")) return {};
    using enum contracts::StatisticKind;
    switch (kind) {
    case mined: return tables.block_id(name);
    case crafted: case used: case broken: case picked_up: case dropped:
        return tables.item_id(name);
    case killed: case killed_by: return tables.entity_type(name);
    case custom: {
        const auto names = contracts::statistic_names(tables.protocol()).custom;
        const auto found = std::ranges::find(names, name);
        if (found != names.end()) return static_cast<std::int32_t>(found - names.begin());
        break;
    }
    }
    return {};
}

bool valid_statistics(const ContentTables& tables, const contracts::Statistics& stats) {
    if (!stats.valid(tables.protocol())) return false;
    for (unsigned i = 0; i < static_cast<unsigned>(contracts::StatisticKind::custom); ++i) {
        const auto kind = static_cast<contracts::StatisticKind>(i);
        for (const auto& entry : stats.group(kind))
            if (!statistic_id(tables, kind, entry.first)) return false;
    }
    return true;
}

} // namespace circuit::protocol
