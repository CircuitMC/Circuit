// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "../server/container_command.hpp"
#include <circuit/protocol/nbt.hpp>

namespace circuit::protocol { class ContentTables; }
namespace circuit::server { class Wire; class BlockPalette; }
namespace circuit::gameplay { struct PlayerInventory; struct BlockEntity; struct Entity; }

namespace circuit::view {
// The display name of an entity in a command reply, with its hover text.
[[nodiscard]] std::optional<protocol::nbt::Tag> data_entity_name(const gameplay::Entity&, const protocol::ContentTables&);
[[nodiscard]] std::optional<protocol::nbt::Tag> data_get_reply(const server::DataAnswer&,
    const runtime::Engine&, const protocol::ContentTables&, protocol::nbt::Tag shown);
// The result is a root containing the requested field. A known missing
// field is distinct from a record the model cannot reconstruct. An empty
// key requests the whole record and never returns just a partial root.
[[nodiscard]] std::optional<protocol::nbt::Tag> entity_data_source(const gameplay::Entity&,
    std::string_view key, const contracts::VersionBundle&, const protocol::ContentTables&,
    const server::Wire&, const server::BlockPalette&);
[[nodiscard]] protocol::nbt::Tag entity_data_query(std::span<const std::string_view> path_and_scale,
    const gameplay::Entity&, const contracts::VersionBundle&, const protocol::ContentTables&,
    const server::Wire&, const server::BlockPalette&);
[[nodiscard]] protocol::nbt::Tag block_data_query(std::span<const std::string_view> args,
    const server::CommandSource&, const contracts::CommandQueue&, const protocol::ContentTables&,
    const server::Wire&);
[[nodiscard]] protocol::nbt::Tag player_data_query(std::span<const std::string_view> path_and_scale,
    const gameplay::PlayerInventory&, std::uint8_t held, bool settled, protocol::nbt::Tag name,
    const protocol::ContentTables&, const server::Wire&);

[[nodiscard]] protocol::nbt::Tag storage_data_query(const protocol::nbt::Tag& value, std::string_view id,
    std::string_view path, std::optional<std::string_view> multiplier, bool modern);
// Compact SNBT for diagnostic arguments and numeric string sources.
[[nodiscard]] std::optional<std::string> storage_text(const protocol::nbt::Tag&);
[[nodiscard]] std::optional<protocol::nbt::Tag> player_data_source(const gameplay::PlayerInventory&,
    std::uint8_t held, bool settled, std::string_view key, const protocol::ContentTables&, const server::Wire&);
[[nodiscard]] std::optional<protocol::nbt::Tag> block_data_source(const gameplay::BlockEntity&,
    gameplay::BlockState, contracts::BlockPos, const protocol::ContentTables&, const server::Wire&);
} // namespace circuit::view
