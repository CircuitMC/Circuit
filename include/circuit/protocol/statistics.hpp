// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/statistics.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::protocol {

// Shared validation for the player file, native checkpoint and play packet.
[[nodiscard]] std::optional<std::int32_t> statistic_id(const ContentTables&, contracts::StatisticKind,
                                                       std::string_view name);
[[nodiscard]] bool valid_statistics(const ContentTables&, const contracts::Statistics&);

} // namespace circuit::protocol
