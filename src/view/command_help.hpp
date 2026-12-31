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

struct ExtraCommands { bool effects{}, spawnpoint{}, recipes{}, spectate{}, attributes{}, items{}, clear{}, default_mode{}, give{}, block_source{}, block_target{}, data{}, player_data{}, storage{}, entity_data{}, advancements{}, loot{}, locate{}, teams{}, criteria{}, minecart_improvements{}, dialogs{}, waypoints{}, transfer{}, administration{}, operations{}, packs{}; std::uint8_t permission{4}; };

[[nodiscard]] OperatorMenu operator_menu(const contracts::VersionBundle&, std::optional<std::uint8_t> difficulty,
                                         bool players, bool messages = false, ExtraCommands extra = {});
[[nodiscard]] bool default_mode_command_enabled(const CommandHelp&);
[[nodiscard]] bool clear_command_enabled(const CommandHelp&);
[[nodiscard]] bool give_command_enabled(const CommandHelp&);
[[nodiscard]] bool loot_command_enabled(const CommandHelp&);
[[nodiscard]] bool data_commands(const CommandHelp&);
[[nodiscard]] bool storage_commands(const CommandHelp&);
[[nodiscard]] bool player_data_commands(const CommandHelp&);
[[nodiscard]] bool entity_data_commands(const CommandHelp&);
[[nodiscard]] bool criteria_commands(const CommandHelp&);
[[nodiscard]] bool team_commands(const CommandHelp&);
[[nodiscard]] bool locate_commands(const CommandHelp&);
[[nodiscard]] bool block_target_commands(const CommandHelp&);
[[nodiscard]] bool block_source_commands(const CommandHelp&);
[[nodiscard]] bool item_commands(const CommandHelp&);
[[nodiscard]] bool attribute_commands(const CommandHelp&);
[[nodiscard]] bool spectate_commands(const CommandHelp&);
[[nodiscard]] bool recipe_commands(const CommandHelp&);
[[nodiscard]] bool personal_spawn_command(const CommandHelp&);
[[nodiscard]] bool effect_commands(const CommandHelp&);
// The world operations of replay tag 303 and the reads of their roots.
[[nodiscard]] bool operation_commands(const CommandHelp&);
[[nodiscard]] bool message_commands(const CommandHelp&);

// An unknown root fails. A recognized terminal has no further usage lines.
[[nodiscard]] std::optional<std::vector<std::string>> command_usage(const CommandHelp&, std::string_view path);

} // namespace circuit::view
