// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/contracts/version.hpp>
#include <circuit/net/link.hpp>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::view {

// Retain exactly the nodes used to declare the authorized command set.
struct CommandHelp;
struct OperatorMenu {
    net::Bytes packet;
    std::shared_ptr<const CommandHelp> help;
};

[[nodiscard]] OperatorMenu operator_menu(const contracts::VersionBundle&, std::optional<std::uint8_t> difficulty,
                                         bool players);

// An unknown root fails. A recognized terminal has no further usage lines.
[[nodiscard]] std::optional<std::vector<std::string>> command_usage(const CommandHelp&, std::string_view path);

} // namespace circuit::view
