// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/statistics.hpp>
#include <circuit/contracts/version.hpp>
#include <expected>

namespace circuit::server::anvil::players {

[[nodiscard]] std::expected<contracts::Statistics, std::string>
read_statistics(std::string_view, const contracts::VersionBundle&);
[[nodiscard]] std::expected<std::string, std::string>
write_statistics(const contracts::Statistics&, const contracts::VersionBundle&);

} // namespace circuit::server::anvil::players
