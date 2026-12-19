// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/container_command.hpp"
#include <circuit/protocol/nbt.hpp>

namespace circuit::protocol { class ContentTables; }
namespace circuit::server { class Wire; }
namespace circuit::gameplay { struct PlayerInventory; struct BlockEntity; }

namespace circuit::view {
[[nodiscard]] protocol::nbt::Tag block_data_query(std::span<const std::string_view> args,
    const server::CommandSource&, const contracts::CommandQueue&, const protocol::ContentTables&,
    const server::Wire&);
[[nodiscard]] protocol::nbt::Tag player_data_query(std::span<const std::string_view> path_and_scale,
    const gameplay::PlayerInventory&, std::uint8_t held, bool settled, protocol::nbt::Tag name,
    const protocol::ContentTables&, const server::Wire&);

[[nodiscard]] protocol::nbt::Tag storage_data_query(const protocol::nbt::Tag& value, std::string_view id,
    std::string_view path, std::optional<std::string_view> multiplier);
// Compact SNBT for diagnostic arguments and numeric string sources.
[[nodiscard]] std::optional<std::string> storage_text(const protocol::nbt::Tag&);
[[nodiscard]] std::optional<protocol::nbt::Tag> player_data_source(const gameplay::PlayerInventory&,
    std::uint8_t held, bool settled, std::string_view key, const protocol::ContentTables&, const server::Wire&);
[[nodiscard]] std::optional<protocol::nbt::Tag> block_data_source(const gameplay::BlockEntity&,
    contracts::BlockPos, const protocol::ContentTables&, const server::Wire&);
} // namespace circuit::view
