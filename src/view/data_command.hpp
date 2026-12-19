// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/container_command.hpp"
#include <circuit/protocol/nbt.hpp>

namespace circuit::protocol { class ContentTables; }
namespace circuit::server { class Wire; }
namespace circuit::gameplay { struct PlayerInventory; }

namespace circuit::view {
[[nodiscard]] protocol::nbt::Tag block_data_query(std::span<const std::string_view> args,
    const server::CommandSource&, const contracts::CommandQueue&, const protocol::ContentTables&,
    const server::Wire&);
[[nodiscard]] protocol::nbt::Tag player_data_query(std::span<const std::string_view> path_and_scale,
    const gameplay::PlayerInventory&, std::uint8_t held, bool settled, protocol::nbt::Tag name,
    const protocol::ContentTables&, const server::Wire&);
} // namespace circuit::view
